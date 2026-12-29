#include "backend.h"

#include "analytics.h"
#include "dependencies.h"
#include "escalation.h"
#include "timetracking.h"
#include "topthree.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThreadPool>
#include <algorithm>
#include <memory>

#include "captureparser.h"
#include "duedate.h"

namespace {

// Within a quadrant: what is still to do first, soonest due on top and then
// newest; what is done below it, most recently finished on top.
bool before(const Task &a, const Task &b) {
    if (a.completed != b.completed)
        return !a.completed;
    if (a.completed) {
        if (a.completedAt != b.completedAt)
            return a.completedAt.isValid() && (!b.completedAt.isValid() || a.completedAt > b.completedAt);
    } else if (a.dueDate != b.dueDate) {
        return a.dueDate.isValid() && (!b.dueDate.isValid() || a.dueDate < b.dueDate);
    }
    if (a.createdAt != b.createdAt)
        return a.createdAt > b.createdAt;
    return a.id < b.id;
}

bool matchesMatrixQuery(const Task &task, const QString &needle) {
    if (needle.isEmpty())
        return true;
    if (task.title.contains(needle, Qt::CaseInsensitive) || task.description.contains(needle, Qt::CaseInsensitive))
        return true;
    for (const QString &tag : task.tags)
        if (tag.contains(needle, Qt::CaseInsensitive))
            return true;
    for (const Subtask &sub : task.subtasks)
        if (sub.title.contains(needle, Qt::CaseInsensitive))
            return true;
    return false;
}

} // namespace

Backend::Backend(TaskStore *store, FilePicker *picker, Notifier *notifier, WakeTimer *wake, QObject *parent)
    : QObject(parent), m_store(store), m_picker(picker), m_notifier(notifier), m_wake(notifier ? wake : nullptr) {
    if (m_picker) {
        connect(m_picker, &FilePicker::openSelected, this, &Backend::readBackup);
        connect(m_picker, &FilePicker::saveSelected, this, &Backend::writeBackup);
        connect(m_picker, &FilePicker::failed, this, &Backend::problem);
    }
    m_showCompleted = m_store->setting(QStringLiteral("showCompleted"), QStringLiteral("1")) != QLatin1String("0");
    connect(m_store, &TaskStore::changed, this, &Backend::refresh);
    // A task the sync changed is no longer what an undo step remembers.
    connect(m_store, &TaskStore::remoteChanged, this,
            [this](const QStringList &ids) { forget(QSet<QString>(ids.cbegin(), ids.cend())); });
    connect(m_store, &TaskStore::dataErased, this, [this] {
        m_history.clear();
        m_undone = 0;
        m_viewId.clear();
        m_matrixSearch.clear();
        m_selectedId.clear();
        m_inspectedId.clear();
        m_sweep.reset();
        armSweepReminder();
        emit historyChanged();
        emit archiveSettingsChanged();
        emit escalationWindowChanged();
        emit matrixSearchChanged();
        emit viewChanged();
        emit selectedIdChanged();
        emit sweepChanged();
        emit sweepReminderChanged();
        emit dashboardChanged();
        emit inspectedTaskChanged();
    });
    m_store->watchFile();
    m_today = m_store->today();
    refresh();

    m_sweepTimer.setSingleShot(true);
    connect(&m_sweepTimer, &QTimer::timeout, this, &Backend::checkSweepReminder);

    // One wake a day, just after midnight, rather than a clock that is polled.
    m_midnight.setSingleShot(true);
    connect(&m_midnight, &QTimer::timeout, this, &Backend::checkDay);
    checkDay();
    // What came due for the archive while the app was closed goes now. The
    // window is not up yet to say so, so that waits for it.
    if (const int swept = sweepArchive(Sweep::AtStart))
        QTimer::singleShot(0, this, [this, swept] {
            emit notice(tr("%Ln completed tasks moved to the archive.", "", swept));
        });

    if (notifier) {
        m_reminders = new ReminderScheduler(m_store, notifier, this);
        connect(m_reminders, &ReminderScheduler::reminded, this, [this](const QString &id) {
            if (const auto task = m_store->task(id))
                emit notice(tr("Reminder: %1").arg(task->title));
        });
        // A snooze that ran out is no longer said on the task's row.
        connect(m_reminders, &ReminderScheduler::moved, this, &Backend::refresh);
        connect(notifier, &Notifier::chosen, this, &Backend::reminderChosen);
        connect(notifier, &Notifier::failed, this,
                [this](const QString &reason) { emit problem(tr("A reminder could not be shown: %1").arg(reason)); });
    }
    if (m_wake) {
        connect(m_wake, &WakeTimer::failed, this, [this](const QString &reason) {
            emit problem(tr("Reminders can't be set up for when GSD is closed: %1").arg(reason));
        });
        applyWake();
    }
    checkSweepReminder();
}

void Backend::setDefaultReminder(int minutes) {
    ReminderSettings settings = m_store->reminderSettings();
    if (minutes < 0 || settings.defaultReminder == minutes)
        return;
    // For tasks to come: one that has an offset keeps it.
    settings.defaultReminder = minutes;
    m_store->setReminderSettings(settings);
    emit reminderSettingsChanged();
}

QVariantList Backend::defaultReminderOffsets() const {
    // The five the other apps offer, and whatever else is set, in order.
    QList<int> offsets{15, 30, 60, 120, 1440};
    if (const int current = defaultReminder(); !offsets.contains(current)) {
        offsets << current;
        std::sort(offsets.begin(), offsets.end());
    }
    QVariantList offered;
    for (const int minutes : offsets)
        offered << minutes;
    return offered;
}

QString Backend::setQuietHours(const QString &start, const QString &end) {
    ReminderSettings settings = m_store->reminderSettings();
    const ReminderSettings before = settings;
    if (start.trimmed().isEmpty() && end.trimmed().isEmpty()) {
        settings.quietStart = settings.quietEnd = QTime();
    } else {
        const QTime from = QTime::fromString(start.trimmed(), QStringLiteral("H:mm"));
        const QTime until = QTime::fromString(end.trimmed(), QStringLiteral("H:mm"));
        if (!from.isValid() || !until.isValid())
            return tr("Write both times on the 24-hour clock, like 22:00 and 07:00");
        if (from == until)
            return tr("Quiet hours need to start and end at different times");
        settings.quietStart = from;
        settings.quietEnd = until;
    }
    if (settings.quietStart != before.quietStart || settings.quietEnd != before.quietEnd) {
        m_store->setReminderSettings(settings);
        emit reminderSettingsChanged();
    }
    return {};
}

QString Backend::describeQuietHours(const QString &start, const QString &end, const QString &) const {
    const QTime from = QTime::fromString(start.trimmed(), QStringLiteral("H:mm"));
    const QTime until = QTime::fromString(end.trimmed(), QStringLiteral("H:mm"));
    if (!from.isValid() || !until.isValid() || from == until)
        return {};
    const QLocale locale;
    return tr("A reminder that falls between %1 and %2 waits until %2.")
        .arg(locale.toString(from, QLocale::ShortFormat), locale.toString(until, QLocale::ShortFormat));
}

bool Backend::remindWhenClosed() const {
    return m_store->setting(QStringLiteral("remindWhenClosed"), QStringLiteral("1")) != QLatin1String("0");
}

void Backend::setRemindWhenClosed(bool on) {
    if (on == remindWhenClosed())
        return;
    m_store->setSetting(QStringLiteral("remindWhenClosed"), on ? QStringLiteral("1") : QStringLiteral("0"));
    applyWake();
    emit remindWhenClosedChanged();
    emit notice(on ? tr("Reminders will come with GSD closed too.") : tr("Reminders will come only while GSD is open."));
}

void Backend::applyWake() {
    if (!m_wake)
        return;
    // With reminders off there is nothing to wake for either.
    const bool wanted = remindersOn() && remindWhenClosed();
    m_wake->setEnabled(wanted);
    m_reminders->setWakeTimer(wanted ? m_wake : nullptr);
}

void Backend::sleeping(bool goingToSleep) {
    if (!goingToSleep)
        checkDay();
}

void Backend::setRemindersOn(bool on) {
    ReminderSettings settings = m_store->reminderSettings();
    if (settings.enabled == on)
        return;
    settings.enabled = on;
    m_store->setReminderSettings(settings);
    applyWake();
    emit remindersOnChanged();
    emit notice(on ? tr("Reminders are on.") : tr("Reminders are off. No task will remind you until they are on again."));
}

void Backend::reminderChosen(const QString &id, const QString &action) {
    if (id == QLatin1String("__weekly_sweep__")) {
        if (m_notifier)
            m_notifier->withdraw(id);
        emit sweepReminderOpened();
        return;
    }
    const auto task = m_store->task(id);
    if (!task)
        return;
    if (action == QLatin1String("complete")) {
        if (!task->completed)
            toggleCompleted(id);
    } else if (action == QLatin1String("snooze")) {
        snooze(id, 60);
    } else {
        select(id);
        emit reminderOpened(id);
    }
}

QString Backend::reminderLabel(int minutes) const {
    if (minutes < 0)
        return tr("No reminder");
    const ReminderLabel label = ReminderLabel::of(minutes);
    switch (label.unit) {
    case ReminderLabel::AtTime:
        return tr("At the due time");
    case ReminderLabel::Minutes:
        return tr("%Ln minutes before", "", label.count);
    case ReminderLabel::Hours:
        return tr("%Ln hours before", "", label.count);
    case ReminderLabel::Days:
        break;
    }
    return tr("%Ln days before", "", label.count);
}

QVariantList Backend::snoozeOptions(const QString &id) const {
    QVariantList options;
    for (const int minutes : Snooze::presets()) {
        const QString label = minutes == 1440    ? tr("Until tomorrow")
                              : minutes == 10080 ? tr("Until next week")
                              : minutes < 60     ? tr("%Ln minutes", "", minutes)
                                                 : tr("%Ln hours", "", minutes / 60);
        options << QVariantMap{{"minutes", minutes}, {"label", label}};
    }
    const auto task = m_store->task(id);
    if (task && task->snoozedUntil.isValid() && task->snoozedUntil > m_store->currentTime())
        options << QVariantMap{{"minutes", 0}, {"label", tr("End the snooze")}};
    return options;
}

void Backend::snooze(const QString &id, int minutes) {
    const auto current = m_store->task(id);
    if (!current || minutes < 0)
        return;
    const QDateTime until = minutes > 0 ? m_store->currentTime().addSecs(qint64(minutes) * 60) : QDateTime();
    const auto snoozed = m_store->snooze(id, until);
    if (!snoozed)
        return;
    record(current, snoozed);
    if (!until.isValid()) {
        emit notice(tr("\"%1\" is no longer snoozed.").arg(current->title));
        return;
    }
    const QDateTime local = snoozed->snoozedUntil.toTimeZone(m_store->timeZone());
    const QLocale locale;
    const QString when = local.date() == m_today
                             ? locale.toString(local.time(), QLocale::ShortFormat)
                             : locale.toString(local.date(), QLocale::ShortFormat) + QLatin1Char(' ')
                                   + locale.toString(local.time(), QLocale::ShortFormat);
    emit notice(tr("\"%1\" is snoozed until %2. Its reminders wait until then.").arg(current->title, when));
}

int Backend::runningTimers() const {
    int running = 0;
    for (const Task &task : m_store->tasks())
        if (TimeTracking::runningSince(task))
            ++running;
    return running;
}

QString Backend::formatMinutes(int minutes, const QString &) const {
    const TimeTracking::Length length = TimeTracking::split(minutes);
    if (minutes < 1)
        return tr("< 1m");
    if (length.hours == 0)
        return tr("%1m").arg(length.minutes);
    if (length.minutes == 0)
        return tr("%1h").arg(length.hours);
    return tr("%1h %2m").arg(length.hours).arg(length.minutes);
}

void Backend::toggleTimer(const QString &id) {
    const auto current = m_store->task(id);
    if (!current) {
        emit notice(tr("Select a task to time first."));
        return;
    }
    if (const auto since = TimeTracking::runningSince(*current)) {
        const auto stopped = m_store->stopTimer(id);
        if (!stopped)
            return;
        record(current, stopped);
        const int thisTime = static_cast<int>(since->msecsTo(m_store->currentTime()) / 60000);
        emit notice(tr("Timer stopped for \"%1\": %2 this time, %3 in all.")
                        .arg(current->title, formatMinutes(thisTime), formatMinutes(TimeTracking::spent(*stopped))));
        return;
    }
    if (current->completed) {
        emit notice(tr("A completed task is not timed. Space brings it back first."));
        return;
    }
    const auto started = m_store->startTimer(id);
    if (!started) {
        emit problem(tr("The timer could not be started"));
        return;
    }
    record(current, started);
    emit notice(tr("Timer started for \"%1\". S stops it.").arg(current->title));
}

QStringList Backend::duePresets() const {
    return {DuePreset::today(m_today).toString(Qt::ISODate), DuePreset::thisWeek(m_today).toString(Qt::ISODate),
            DuePreset::nextWeek(m_today).toString(Qt::ISODate)};
}

void Backend::checkDay() {
    const QDate today = m_store->today();
    if (today != m_today) {
        m_today = today;
        emit todayChanged();
        // A new day is also the last one for some of the trash.
        m_store->purgeTrash();
        refresh();
        // And the day some completed tasks have waited long enough.
        if (const int swept = sweepArchive(Sweep::ByItself))
            emit notice(tr("%Ln completed tasks archived. Ctrl+Z brings them back.", "", swept));
    }
    // Coming back to the window is also a moment to look at the reminders:
    // the clock may have been set, or the machine may have slept.
    if (m_reminders)
        m_reminders->check();
    checkSweepReminder();
    const QDateTime midnight = DueTime::at(today.addDays(1), QTime(0, 0), m_store->timeZone());
    m_midnight.start(std::max<qint64>(1000, m_store->currentTime().msecsTo(midnight) + 1000));
}

QList<QObject *> Backend::quadrants() const {
    QList<QObject *> lists;
    for (const TaskListModel &list : m_lists)
        lists << const_cast<TaskListModel *>(&list);
    return lists;
}

QString Backend::storeProblem() const {
    return m_store->isOpen() ? QString() : tr("Your tasks could not be opened: %1").arg(m_store->error());
}

void Backend::setMatrixSearch(const QString &query) {
    if (m_matrixSearch == query)
        return;
    m_matrixSearch = query;
    emit matrixSearchChanged();
    refresh();
}

void Backend::refresh() {
    const QString needle = m_matrixSearch.trimmed();
    QList<Task> allMatrixTasks;
    QList<Task> sorted[4];
    QList<ShelfEntry> savedEntries;
    for (const Task &task : m_store->tasks()) {
        if (task.savedAt.isValid()) {
            savedEntries << ShelfEntry{task, task.savedAt};
            continue;
        }
        allMatrixTasks << task;
        if (task.completed && !m_showCompleted)
            continue;
        if (!needle.isEmpty() && !matchesMatrixQuery(task, needle))
            continue;
        sorted[static_cast<int>(task.quadrant())] << task;
    }

    // Where the selection sat, to land beside it should its task be gone.
    const int was = quadrantOf(m_selectedId);
    const int row = was < 0 ? -1 : m_lists[was].indexOf(m_selectedId);
    const int viewRow = m_viewList.indexOf(m_selectedId);

    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const std::optional<int> escWindow = Escalation::windowDaysForSetting(m_store->escalationWindow());
    const TopThree::Picks picks = TopThree::todaysPicks(m_store->tasks(), now, zone);
    QHash<QString, int> todayRanks;
    for (int i = 0; i < picks.picks.size(); ++i)
        todayRanks.insert(picks.picks[i], i + 1);

    // Counted over every task: a blocker may be hidden, or saved for later.
    const DependencyGraph::Counts links = DependencyGraph::counts(m_store->tasks());
    for (int i = 0; i < 4; ++i) {
        std::sort(sorted[i].begin(), sorted[i].end(), before);
        m_lists[i].setTasks(sorted[i], m_today, zone, now, links, escWindow, todayRanks);
    }
    m_saved.setEntries(savedEntries, m_today, zone);
    QList<ShelfEntry> archive, trash;
    for (const ArchivedTask &archived : m_store->archived())
        archive << ShelfEntry{archived.task, archived.archivedAt};
    for (const DeletedTask &trashed : m_store->trashed())
        trash << ShelfEntry{trashed.task, trashed.deletedAt};
    m_archived.setEntries(archive, m_today, zone);
    m_trashed.setEntries(trash, m_today, zone);
    // The open view's list, should there be one. A view that was deleted
    // or replaced away closes.
    const auto open = smartView(m_viewId);
    if (!m_viewId.isEmpty() && !open) {
        m_viewId.clear();
        emit viewChanged();
    }
    QList<Task> viewListed = open ? SmartViews::list(open->criteria, m_store->tasks(), now, zone) : QList<Task>();
    if (!needle.isEmpty() && !viewListed.isEmpty())
        viewListed.removeIf([&](const Task &task) { return !matchesMatrixQuery(task, needle); });
    m_viewList.setTasks(viewListed, m_today, zone, now, links, escWindow, todayRanks);

    // Tally caption figures for whichever task set is currently shown.
    const bool isFiltered = open.has_value() || !needle.isEmpty();
    QList<Task> counted;
    int matchCount = 0;
    if (open.has_value()) {
        counted = viewListed;
        matchCount = static_cast<int>(viewListed.size());
    } else if (!needle.isEmpty()) {
        for (int i = 0; i < 4; ++i)
            counted << sorted[i];
        matchCount = static_cast<int>(counted.size());
    } else {
        counted = allMatrixTasks;
        for (int i = 0; i < 4; ++i)
            matchCount += static_cast<int>(sorted[i].size());
    }
    int activeCnt = 0, completedCnt = 0, overdueCnt = 0;
    for (const Task &task : counted) {
        if (task.completed) {
            ++completedCnt;
        } else {
            ++activeCnt;
            if (task.dueDate.isValid() && DueTime::dateOf(task.dueDate, zone) < m_today)
                ++overdueCnt;
        }
    }
    m_matrixCaption = {{"active", activeCnt},
                       {"completed", completedCnt},
                       {"overdue", overdueCnt},
                       {"total", activeCnt + completedCnt},
                       {"matchCount", matchCount},
                       {"isFiltered", isFiltered}};
    if (m_sweep.has_value())
        settleSweep();
    if (!m_inspectedId.isEmpty() && !m_store->task(m_inspectedId).has_value())
        m_inspectedId.clear();
    emit tasksChanged();
    emit sweepChanged();
    emit dashboardChanged();
    emit inspectedTaskChanged();

    if (open) {
        // In a view the selection keeps to its list.
        if (m_viewList.indexOf(m_selectedId) < 0) {
            const QList<Task> &left = m_viewList.tasks();
            select(left.isEmpty() ? QString()
                                  : left[std::clamp<qsizetype>(viewRow, 0, left.size() - 1)].id);
        }
    } else if (!m_selectedId.isEmpty() && quadrantOf(m_selectedId) < 0) {
        // Out of a view the selected task may not be in the matrix at all,
        // a completed one that is hidden there, say.
        const QList<Task> left = was < 0 ? QList<Task>() : m_lists[was].tasks();
        select(left.isEmpty() ? QString() : left[std::clamp<qsizetype>(row, 0, left.size() - 1)].id);
    }
}

std::optional<SmartView> Backend::smartView(const QString &id) const {
    if (id.isEmpty())
        return std::nullopt;
    for (const SmartView &view : SmartViews::builtIns())
        if (view.id == id)
            return view;
    for (const SmartView &view : m_store->customViews())
        if (view.id == id)
            return view;
    return std::nullopt;
}

QVariantList Backend::views() const {
    QList<SmartView> ordered;
    const QList<SmartView> all = SmartViews::builtIns() + m_store->customViews();
    const QStringList pinned = m_store->pinnedViews();
    for (const QString &id : pinned)
        for (const SmartView &view : all)
            if (view.id == id)
                ordered << view;
    for (const SmartView &view : all)
        if (!pinned.contains(view.id))
            ordered << view;
    QVariantList listed;
    for (const SmartView &view : ordered) {
        int count = 0;
        for (const Task &task : m_store->tasks())
            if (view.criteria.matches(task, m_store->tasks(), m_store->currentTime(), m_store->timeZone()))
                ++count;
        listed << QVariantMap{{"id", view.id},
                              {"name", view.name},
                              {"count", count},
                              {"builtIn", view.builtIn},
                              {"pinned", pinned.contains(view.id)}};
    }
    return listed;
}

void Backend::setViewId(const QString &id) {
    const QString wanted = smartView(id) ? id : QString();
    if (wanted == m_viewId)
        return;
    m_viewId = wanted;
    emit viewChanged();
    refresh();
    // A view opens on its first task.
    if (!m_viewId.isEmpty() && m_viewList.count() > 0 && m_viewList.indexOf(m_selectedId) < 0)
        select(m_viewList.tasks().first().id);
}

QString Backend::viewName() const {
    const auto open = smartView(m_viewId);
    return open ? open->name : QString();
}

void Backend::moveInView(int delta) {
    const QList<Task> &listed = m_viewList.tasks();
    if (listed.isEmpty())
        return;
    const int row = m_viewList.indexOf(m_selectedId);
    select(listed[std::clamp<qsizetype>(row < 0 ? 0 : row + delta, 0, listed.size() - 1)].id);
}

void Backend::togglePin(const QString &id) {
    if (!smartView(id))
        return;
    QStringList pinned = m_store->pinnedViews();
    if (pinned.contains(id)) {
        pinned.removeAll(id);
    } else if (pinned.size() >= SmartViews::maxPinned) {
        emit notice(tr("Five views can be pinned. Unpin one first."));
        return;
    } else {
        pinned << id;
    }
    m_store->setPinnedViews(pinned);
}

QVariantMap Backend::view(const QString &id) const {
    SmartView shown;
    for (const SmartView &custom : m_store->customViews())
        if (custom.id == id)
            shown = custom;
    const FilterCriteria &criteria = shown.criteria;
    const QTimeZone zone = m_store->timeZone();
    QStringList tags;
    for (const QString &tag : criteria.tags)
        tags << tag;
    return {{"id", shown.id},
            {"name", shown.name},
            {"status", criteria.status == FilterCriteria::Status::Active      ? QStringLiteral("active")
                       : criteria.status == FilterCriteria::Status::Completed ? QStringLiteral("completed")
                                                                              : QStringLiteral("all")},
            {"quadrants", criteria.quadrants},
            {"tags", tags.join(QStringLiteral(", "))},
            {"dueFrom", criteria.dueFrom.isValid() ? DueTime::dateOf(criteria.dueFrom, zone).toString(Qt::ISODate)
                                                   : QString()},
            {"dueUntil", criteria.dueUntil.isValid() ? DueTime::dateOf(criteria.dueUntil, zone).toString(Qt::ISODate)
                                                     : QString()},
            {"overdue", criteria.overdue},
            {"dueToday", criteria.dueToday},
            {"dueThisWeek", criteria.dueThisWeek},
            {"noDueDate", criteria.noDueDate},
            {"recurrence", criteria.recurrence},
            {"recentlyAdded", criteria.recentlyAdded},
            {"recentlyCompleted", criteria.recentlyCompleted},
            {"readyToWork", criteria.readyToWork},
            {"search", criteria.searchQuery}};
}

QString Backend::saveView(const QString &id, const QVariantMap &form) {
    SmartView saved;
    bool known = false;
    for (const SmartView &custom : m_store->customViews())
        if (custom.id == id) {
            saved = custom;
            known = true;
        }
    if (!id.isEmpty() && !known)
        return tr("This view is no longer here");
    const QDateTime now = m_store->currentTime();
    if (!known) {
        if (m_store->customViews().size() >= SmartViews::maxViews)
            return tr("There can be 100 views of your own at most");
        saved.id = newId(12);
        saved.icon = QStringLiteral("filter");
        saved.createdAt = now;
    }
    saved.updatedAt = now;
    saved.name = form.value("name").toString().trimmed();
    if (saved.name.isEmpty())
        return tr("A view needs a name");
    if (saved.name.size() > SmartViews::maxNameTyped)
        return tr("A view's name can be 60 characters at most");

    FilterCriteria &criteria = saved.criteria;
    const QTimeZone zone = m_store->timeZone();
    const QString status = form.value("status").toString();
    criteria.status = status == QLatin1String("active")      ? FilterCriteria::Status::Active
                      : status == QLatin1String("completed") ? FilterCriteria::Status::Completed
                                                             : FilterCriteria::Status::All;
    criteria.quadrants = form.value("quadrants").toStringList();
    static const QRegularExpression separators(QStringLiteral("[,\\s]+"));
    QStringList tags = form.value("tags").toString().split(separators, Qt::SkipEmptyParts);
    for (QString &tag : tags)
        if (tag.startsWith(QLatin1Char('#')))
            tag.remove(0, 1);
    criteria.tags = TaskValidator::normalizeTags(tags);
    for (const QString &tag : criteria.tags)
        if (tag.size() > 30)
            return tr("Tags must be 1 to 30 characters");
    if (form.contains("dueFrom")) {
        const QString text = form.value("dueFrom").toString().trimmed();
        if (text.isEmpty()) {
            criteria.dueFrom = {};
        } else {
            const QDate date = QDate::fromString(text, Qt::ISODate);
            if (!date.isValid())
                return tr("Write the date as year-month-day, like 2026-12-31");
            if (!criteria.dueFrom.isValid() || DueTime::dateOf(criteria.dueFrom, zone) != date)
                criteria.dueFrom = DueTime::at(date, QTime(0, 0), zone);
        }
    }
    if (form.contains("dueUntil")) {
        const QString text = form.value("dueUntil").toString().trimmed();
        if (text.isEmpty()) {
            criteria.dueUntil = {};
        } else {
            const QDate date = QDate::fromString(text, Qt::ISODate);
            if (!date.isValid())
                return tr("Write the date as year-month-day, like 2026-12-31");
            if (!criteria.dueUntil.isValid() || DueTime::dateOf(criteria.dueUntil, zone) != date)
                criteria.dueUntil = DueTime::endOfDay(date, zone);
        }
    }
    if (criteria.dueFrom.isValid() && criteria.dueUntil.isValid() && criteria.dueFrom > criteria.dueUntil)
        return tr("The start date must not be after the end date");
    criteria.overdue = form.value("overdue").toBool();
    criteria.dueToday = form.value("dueToday").toBool();
    criteria.dueThisWeek = form.value("dueThisWeek").toBool();
    criteria.noDueDate = form.value("noDueDate").toBool();
    criteria.recurrence = form.value("recurrence").toStringList();
    criteria.recentlyAdded = form.value("recentlyAdded").toBool();
    criteria.recentlyCompleted = form.value("recentlyCompleted").toBool();
    criteria.readyToWork = form.value("readyToWork").toBool();
    criteria.searchQuery = form.value("search").toString().trimmed();
    if (criteria.searchQuery.size() > 600)
        return tr("The text to look for can be 600 characters at most");

    if (!m_store->putView(saved))
        return tr("This view could not be saved");
    if (m_viewId == saved.id) {
        emit viewChanged();
        refresh();
    } else {
        setViewId(saved.id);
    }
    return {};
}

void Backend::deleteView(const QString &id) {
    const auto gone = smartView(id);
    if (!gone || gone->builtIn || !m_store->removeView(id))
        return;
    emit notice(tr("The view \"%1\" was deleted.").arg(gone->name));
}

int Backend::quadrantOf(const QString &id) const {
    if (!id.isEmpty())
        for (int i = 0; i < 4; ++i)
            if (m_lists[i].indexOf(id) >= 0)
                return i;
    return -1;
}

void Backend::select(const QString &id) {
    if (m_selectedId == id)
        return;
    m_selectedId = id;
    emit selectedIdChanged();
}

void Backend::setShowCompleted(bool show) {
    if (m_showCompleted == show)
        return;
    m_showCompleted = show;
    m_store->setSetting(QStringLiteral("showCompleted"), show ? QStringLiteral("1") : QStringLiteral("0"));
    emit showCompletedChanged();
    refresh();
}

QVariantMap Backend::preview(const QString &text) const {
    const ParsedCapture parsed = CaptureParser::parse(text);
    return {{"title", parsed.title},
            {"quadrant", static_cast<int>(quadrantFor(parsed.urgent, parsed.important))},
            {"tags", parsed.tags}};
}

QString Backend::capture(const QString &text, int quadrantOverride) {
    if (!m_store->isOpen())
        return storeProblem();
    const ParsedCapture parsed = CaptureParser::parse(text);
    if (parsed.title.isEmpty())
        return tr("Type a title first");
    if (parsed.title.size() > 80)
        return tr("A title can be 80 characters at most");
    Task draft;
    draft.title = parsed.title;
    if (quadrantOverride >= 0 && quadrantOverride <= 3) {
        const auto q = static_cast<Quadrant>(quadrantOverride);
        draft.urgent = quadrantUrgent(q);
        draft.important = quadrantImportant(q);
    } else {
        draft.urgent = parsed.urgent;
        draft.important = parsed.important;
    }
    draft.tags = parsed.tags;
    // Links leave the title for the note, each on its own line, as typed.
    draft.description = parsed.urls.join(QLatin1Char('\n'));
    if (draft.description.size() > 600)
        return tr("A note can be 600 characters at most");
    const auto added = m_store->add(draft);
    if (!added)
        return tr("This task could not be saved");
    record(std::nullopt, added);
    select(added->id);
    return {};
}

QString Backend::clipboardText() const {
    const QClipboard *cb = QGuiApplication::clipboard();
    return cb ? cb->text() : QString();
}

bool Backend::hasMultiLineClipboard() const {
    const QString text = clipboardText();
    if (!text.contains(QLatin1Char('\n')) && !text.contains(QLatin1Char('\r')))
        return false;
    static const QRegularExpression lineBreak(QStringLiteral("\\r?\\n|\\r"));
    const QStringList rawLines = text.split(lineBreak);
    int visible = 0;
    for (const QString &line : rawLines) {
        if (!line.trimmed().isEmpty() && ++visible >= 2)
            return true;
    }
    return false;
}

QString Backend::captureLines(const QString &multiLineText, int quadrantOverride) {
    if (!m_store->isOpen())
        return storeProblem();
    static const QRegularExpression lineBreak(QStringLiteral("\\r?\\n|\\r"));
    QStringList visibleLines;
    for (const QString &line : multiLineText.split(lineBreak)) {
        if (!line.trimmed().isEmpty())
            visibleLines << line;
    }
    if (visibleLines.size() < 2)
        return capture(multiLineText, quadrantOverride);
    if (visibleLines.size() > 20)
        return tr("Paste up to 20 lines at a time.");

    QList<ParsedCapture> parsedItems;
    for (const QString &line : visibleLines) {
        const ParsedCapture parsed = CaptureParser::parse(line);
        if (!parsed.title.isEmpty())
            parsedItems << parsed;
    }
    if (parsedItems.isEmpty())
        return tr("Type a title first");

    for (int i = 0; i < parsedItems.size(); ++i) {
        if (parsedItems[i].title.size() > 80)
            return tr("Line %1 is over 80 characters, so nothing was added.").arg(i + 1);
        if (parsedItems[i].urls.join(QLatin1Char('\n')).size() > 600)
            return tr("A note can be 600 characters at most");
    }

    Step step;
    QString lastId;
    for (const ParsedCapture &parsed : parsedItems) {
        Task draft;
        draft.title = parsed.title;
        if (quadrantOverride >= 0 && quadrantOverride <= 3) {
            const auto q = static_cast<Quadrant>(quadrantOverride);
            draft.urgent = quadrantUrgent(q);
            draft.important = quadrantImportant(q);
        } else {
            draft.urgent = parsed.urgent;
            draft.important = parsed.important;
        }
        draft.tags = parsed.tags;
        draft.description = parsed.urls.join(QLatin1Char('\n'));
        const auto added = m_store->add(draft);
        if (!added)
            break;
        step << Change{std::nullopt, added};
        lastId = added->id;
    }
    if (!step.isEmpty()) {
        record(step);
        select(lastId);
    }
    if (step.size() < parsedItems.size())
        return tr("Added %1 of %2 lines. The rest were not added.").arg(step.size()).arg(parsedItems.size());
    emit notice(tr("Added %Ln tasks. Ctrl+Z removes them.", "", static_cast<int>(step.size())));
    return {};
}

void Backend::toggleCompleted(const QString &id) {
    const auto current = m_store->task(id);
    if (!current)
        return;
    std::optional<Task> next;
    const auto changed = m_store->setCompleted(id, !current->completed, &next);
    if (!changed)
        return;
    Step step{{current, changed}};
    if (next) {
        step << Change{std::nullopt, next};
        emit notice(tr("Done. \"%1\" repeats, so the next one was added.").arg(current->title));
    }
    record(step);
}

void Backend::moveToQuadrant(const QString &id, int quadrant) {
    const auto current = m_store->task(id);
    if (!current || quadrant < 0 || quadrant > 3 || static_cast<int>(current->quadrant()) == quadrant)
        return;
    if (const auto changed = m_store->setQuadrant(id, static_cast<Quadrant>(quadrant)))
        record(current, changed);
}

void Backend::remove(const QString &id) {
    const auto current = m_store->task(id);
    if (!current)
        return;
    // The tasks that waited for it stop waiting, and taking the delete
    // back has them wait again: all of it is one step.
    const QList<Task> waiting = DependencyGraph::blocking(m_store->tasks(), *current);
    if (!m_store->remove(id))
        return;
    Step step{Change{current, std::nullopt, Shelf::Trash}};
    for (const Task &before : waiting)
        step << Change{before, m_store->task(before.id), Shelf::Trash};
    record(step);
    emit notice(tr("Deleted \"%1\". Ctrl+Z brings it back.").arg(current->title));
}

void Backend::record(const Step &step) {
    // A new step drops whatever was undone: there is no redoing past it.
    m_history.resize(m_history.size() - m_undone);
    m_undone = 0;
    m_history << step;
    // Plenty for a session, and it keeps a long one from growing without end.
    if (m_history.size() > 200)
        m_history.removeFirst();
    emit historyChanged();
}

void Backend::apply(const std::optional<Task> &from, const std::optional<Task> &to, Shelf shelf) {
    if (!to) {
        if (shelf == Shelf::Archive)
            m_store->archive({from->id});
        else
            m_store->remove(from->id);
    } else if (!from) {
        // The task this step made or sent away is on its shelf meanwhile.
        if (shelf == Shelf::Archive ? m_store->unarchive(to->id) : m_store->restore(to->id))
            select(to->id);
    } else {
        Task task = *to;
        if (m_store->update(task))
            select(task.id);
    }
}

void Backend::forget(const QSet<QString> &ids) {
    auto touches = [&](const Step &step) {
        return std::any_of(step.cbegin(), step.cend(), [&](const Change &change) {
            return ids.contains(change.before ? change.before->id : change.after->id);
        });
    };
    // The undone steps are the last m_undone of the list, so those are
    // counted as they go.
    const qsizetype firstUndone = m_history.size() - m_undone;
    QList<Step> kept;
    qsizetype undone = 0;
    for (qsizetype i = 0; i < m_history.size(); ++i) {
        if (touches(m_history[i]))
            continue;
        kept << m_history[i];
        undone += i >= firstUndone ? 1 : 0;
    }
    if (kept.size() == m_history.size())
        return;
    m_history = kept;
    m_undone = undone;
    emit historyChanged();
}

void Backend::archive(const QString &id) {
    const auto current = m_store->task(id);
    if (!current)
        return;
    if (!current->completed) {
        emit notice(tr("Only a completed task can be archived. Space completes this one."));
        return;
    }
    if (m_store->archive({id}).isEmpty())
        return;
    record(Step{{current, std::nullopt, Shelf::Archive}});
    emit notice(tr("Archived \"%1\". Ctrl+Z brings it back.").arg(current->title));
}

void Backend::archiveCompleted() {
    QStringList ids;
    for (const Task &task : m_store->tasks())
        if (task.completed)
            ids << task.id;
    Step step;
    for (const QString &id : ids)
        step << Change{m_store->task(id), std::nullopt, Shelf::Archive};
    if (ids.isEmpty()) {
        emit notice(tr("There are no completed tasks to archive."));
        return;
    }
    const QStringList gone = m_store->archive(ids);
    if (gone.isEmpty()) {
        emit problem(tr("The tasks could not be archived, so nothing was changed"));
        return;
    }
    record(step);
    emit notice(tr("%Ln completed tasks archived. Ctrl+Z brings them back.", "", static_cast<int>(gone.size())));
}

void Backend::syncedClean() {
    if (const int swept = sweepArchive(Sweep::AfterSync))
        emit notice(tr("%Ln completed tasks archived. Ctrl+Z brings them back.", "", swept));
}

int Backend::sweepArchive(Sweep how) {
    if (how != Sweep::AfterSync && m_syncing && m_syncing())
        return 0;
    const QStringList due = m_store->dueForArchive();
    if (due.isEmpty())
        return 0;
    Step step;
    for (const QString &id : due)
        step << Change{m_store->task(id), std::nullopt, Shelf::Archive};
    const QStringList gone = m_store->archive(due);
    if (gone.isEmpty()) {
        emit problem(tr("The tasks could not be archived, so nothing was changed"));
        return 0;
    }
    // A step like any other, so the ones before it still undo in order.
    if (how != Sweep::AtStart)
        record(step);
    return static_cast<int>(gone.size());
}

void Backend::setAutoArchive(bool on) {
    ArchiveSettings settings = m_store->archiveSettings();
    if (settings.enabled == on)
        return;
    settings.enabled = on;
    m_store->setArchiveSettings(settings);
    emit archiveSettingsChanged();
    if (const int swept = sweepArchive(Sweep::ByItself))
        emit notice(tr("%Ln completed tasks archived. Ctrl+Z brings them back.", "", swept));
}

void Backend::setArchiveAfterDays(int days) {
    ArchiveSettings settings = m_store->archiveSettings();
    if (settings.afterDays == days || !ArchiveSettings::offers(days))
        return;
    settings.afterDays = days;
    m_store->setArchiveSettings(settings);
    emit archiveSettingsChanged();
    if (const int swept = sweepArchive(Sweep::ByItself))
        emit notice(tr("%Ln completed tasks archived. Ctrl+Z brings them back.", "", swept));
}

void Backend::restoreArchived(const QString &id) {
    if (!m_store->unarchive(id))
        return;
    const auto task = m_store->task(id);
    record(Step{{std::nullopt, task, Shelf::Archive}});
    emit notice(tr("Restored \"%1\".").arg(task->title));
}

void Backend::restoreTrashed(const QString &id) {
    if (!m_store->restore(id))
        return;
    const auto task = m_store->task(id);
    record(Step{{std::nullopt, task, Shelf::Trash}});
    emit notice(tr("Restored \"%1\".").arg(task->title));
}

void Backend::deleteArchived(const QString &id) {
    if (m_store->deleteArchived(id))
        forget({id});
}

void Backend::deleteTrashed(const QString &id) {
    if (m_store->deleteTrashed(id))
        forget({id});
}

void Backend::emptyTrash() {
    QSet<QString> ids;
    for (const DeletedTask &trashed : m_store->trashed())
        ids << trashed.task.id;
    if (m_store->emptyTrash() > 0)
        forget(ids);
}

void Backend::undo() {
    if (!canUndo())
        return;
    const Step step = m_history[m_history.size() - 1 - m_undone];
    ++m_undone;
    // Backwards, so the selection ends on the task the step began with.
    for (auto change = step.crbegin(); change != step.crend(); ++change)
        apply(change->after, change->before, change->shelf);
    emit historyChanged();
}

void Backend::redo() {
    if (!canRedo())
        return;
    --m_undone;
    const Step step = m_history[m_history.size() - 1 - m_undone];
    for (const Change &change : step)
        apply(change.before, change.after, change.shelf);
    emit historyChanged();
}

void Backend::moveSelection(int dx, int dy) {
    int quadrant = quadrantOf(m_selectedId);
    if (quadrant < 0) {
        // Nothing selected yet: any arrow lands on the first task there is.
        for (const TaskListModel &list : m_lists) {
            if (list.count() > 0) {
                select(list.tasks().first().id);
                return;
            }
        }
        return;
    }
    const int row = m_lists[quadrant].indexOf(m_selectedId);
    if (dy != 0) {
        const int next = row + (dy > 0 ? 1 : -1);
        if (next >= 0 && next < m_lists[quadrant].count()) {
            select(m_lists[quadrant].tasks()[next].id);
            return;
        }
        // Off the end of a list: on into the quadrant above or below.
        const int other = quadrant + (dy > 0 ? 2 : -2);
        if (other < 0 || other > 3 || m_lists[other].count() == 0)
            return;
        const QList<Task> &tasks = m_lists[other].tasks();
        select(dy > 0 ? tasks.first().id : tasks.last().id);
        return;
    }
    if (dx != 0) {
        const bool onTheLeft = quadrant % 2 == 0;
        if (onTheLeft != (dx > 0))
            return;
        const int other = quadrant + (dx > 0 ? 1 : -1);
        if (m_lists[other].count() == 0)
            return;
        select(m_lists[other].tasks()[std::min(row, m_lists[other].count() - 1)].id);
    }
}

QVariantList Backend::find(const QString &query, int limit) const {
    // The whole trimmed text as one piece, as every GSD client searches.
    const QString needle = query.trimmed().toLower();
    if (needle.isEmpty())
        return {};
    QList<Task> found;
    for (const Task &task : m_store->tasks()) {
        if (task.completed)
            continue;
        bool matches = task.title.toLower().contains(needle) || task.description.toLower().contains(needle);
        for (qsizetype i = 0; !matches && i < task.tags.size(); ++i)
            matches = task.tags[i].toLower().contains(needle);
        for (qsizetype i = 0; !matches && i < task.subtasks.size(); ++i)
            matches = task.subtasks[i].title.toLower().contains(needle);
        if (matches)
            found << task;
    }
    std::sort(found.begin(), found.end(), before);
    QVariantList results;
    for (qsizetype i = 0; i < found.size() && i < limit; ++i) {
        QStringList tags;
        for (const QString &tag : found[i].tags)
            tags << QLatin1Char('#') + tag;
        results << QVariantMap{{"id", found[i].id},
                               {"title", found[i].title},
                               {"detail", tags.join(QLatin1Char(' '))},
                               {"quadrant", static_cast<int>(found[i].quadrant())},
                               {"saved", found[i].savedAt.isValid()}};
    }
    return results;
}

QVariantMap Backend::task(const QString &id) const {
    const auto current = m_store->task(id);
    if (!current)
        return {};
    const QTimeZone zone = m_store->timeZone();
    QString dueDate, dueTime;
    if (current->dueDate.isValid()) {
        dueDate = DueTime::dateOf(current->dueDate, zone).toString(Qt::ISODate);
        if (const auto time = DueTime::timeOf(current->dueDate, zone))
            dueTime = time->toString(QStringLiteral("HH:mm"));
    }
    // The tasks it waits for that are here to be shown, and the titles of
    // the ones that wait for it.
    QVariantList blockers;
    for (const QString &dependency : current->dependencies)
        if (const auto blocker = m_store->task(dependency))
            blockers << QVariantMap{{"id", blocker->id}, {"title", blocker->title}, {"completed", blocker->completed}};
    QStringList blocking;
    for (const Task &waiting : DependencyGraph::blocking(m_store->tasks(), *current))
        blocking << waiting.title;
    QVariantList subtasks;
    for (const Subtask &subtask : current->subtasks)
        subtasks << QVariantMap{{"id", subtask.id}, {"title", subtask.title}, {"completed", subtask.completed}};
    // The reminder as the editor offers it: none, or the offset the task
    // has, or with none of its own the one it would be written with.
    const int offset = ReminderOffset::effective(*current, m_store->reminderSettings().defaultReminder);
    const int reminder = current->notificationEnabled ? offset : -1;
    QVariantList reminderOptions{QVariantMap{{"minutes", -1}, {"label", reminderLabel(-1)}}};
    for (const int minutes : ReminderOptions::including(offset))
        reminderOptions << QVariantMap{{"minutes", minutes}, {"label", reminderLabel(minutes)}};
    const QDateTime now = m_store->currentTime();
    const double snoozedMs = current->snoozedUntil.isValid() && current->snoozedUntil > now && !current->completed
                                 ? static_cast<double>(current->snoozedUntil.toMSecsSinceEpoch())
                                 : 0.0;
    return {{"id", current->id},
            {"title", current->title},
            {"note", current->description},
            {"urgent", current->urgent},
            {"important", current->important},
            {"completed", current->completed},
            {"tags", current->tags.join(QStringLiteral(", "))},
            {"dueDate", dueDate},
            {"dueTime", dueTime},
            {"recurrence", current->recurrence},
            {"reminder", reminder},
            {"reminderOptions", reminderOptions},
            {"snoozedUntilMs", snoozedMs},
            {"subtasks", subtasks},
            {"blockers", blockers},
            {"blocking", blocking},
            {"estimate", current->estimatedMinutes ? QString::number(*current->estimatedMinutes) : QString()},
            {"tracked", TimeTracking::spent(*current)},
            {"timed", !current->timeEntries.isEmpty()}};
}

QVariantMap Backend::blankTask(const QString &captureText, int quadrantOverride) const {
    const ParsedCapture parsed = CaptureParser::parse(captureText);
    bool urgent = parsed.urgent;
    bool important = parsed.important;
    if (quadrantOverride >= 0 && quadrantOverride <= 3) {
        const auto q = static_cast<Quadrant>(quadrantOverride);
        urgent = quadrantUrgent(q);
        important = quadrantImportant(q);
    }
    const int offset = m_store->reminderSettings().defaultReminder;
    QVariantList reminderOptions{QVariantMap{{"minutes", -1}, {"label", reminderLabel(-1)}}};
    for (const int minutes : ReminderOptions::including(offset))
        reminderOptions << QVariantMap{{"minutes", minutes}, {"label", reminderLabel(minutes)}};
    return {{"id", QString()},
            {"title", parsed.title},
            {"note", parsed.urls.join(QLatin1Char('\n'))},
            {"urgent", urgent},
            {"important", important},
            {"completed", false},
            {"tags", parsed.tags.join(QStringLiteral(", "))},
            {"dueDate", QString()},
            {"dueTime", QString()},
            {"recurrence", QStringLiteral("none")},
            {"reminder", offset},
            {"reminderOptions", reminderOptions},
            {"snoozedUntilMs", 0.0},
            {"subtasks", QVariantList{}},
            {"blockers", QVariantList{}},
            {"blocking", QStringList{}},
            {"estimate", QString()},
            {"tracked", 0},
            {"timed", false}};
}

QString Backend::populateFromDraft(Task &edited, const Task *current, const QVariantMap &draft) const {
    edited.title = draft.value("title").toString().trimmed();
    edited.description = draft.value("note").toString().trimmed();
    edited.urgent = draft.value("urgent").toBool();
    edited.important = draft.value("important").toBool();
    // Tags are typed apart by commas or spaces, with or without the hash.
    static const QRegularExpression separators(QStringLiteral("[,\\s]+"));
    QStringList typed = draft.value("tags").toString().split(separators, Qt::SkipEmptyParts);
    for (QString &tag : typed)
        if (tag.startsWith(QLatin1Char('#')))
            tag.remove(0, 1);
    edited.tags = TaskValidator::normalizeTags(typed);

    if (edited.title.isEmpty())
        return tr("Type a title first");
    if (edited.title.size() > 80)
        return tr("A title can be 80 characters at most");
    if (edited.description.size() > 600)
        return tr("A note can be 600 characters at most");
    if (edited.tags.size() > 20)
        return tr("A task can have 20 tags at most");
    for (const QString &tag : edited.tags)
        if (tag.size() > 30)
            return tr("A tag can be 30 characters at most");

    const QTimeZone zone = m_store->timeZone();
    const QString dateText = draft.value("dueDate").toString().trimmed();
    const QString timeText = draft.value("dueTime").toString().trimmed();
    if (dateText.isEmpty()) {
        if (!timeText.isEmpty())
            return tr("A time needs a date to go with it");
        edited.dueDate = {};
    } else {
        const QDate date = QDate::fromString(dateText, Qt::ISODate);
        if (!date.isValid())
            return tr("Write the date as year-month-day, like 2026-12-31");
        std::optional<QTime> time;
        if (!timeText.isEmpty()) {
            time = QTime::fromString(timeText, QStringLiteral("H:mm"));
            if (!time->isValid())
                return tr("Write the time on the 24-hour clock, like 14:30");
        }
        if (!edited.dueDate.isValid() || DueTime::dateOf(edited.dueDate, zone) != date)
            edited.dueDate = DueTime::onDate(edited.dueDate, date, zone);
        const auto had = DueTime::timeOf(edited.dueDate, zone);
        const bool sameTime = had && time ? had->hour() == time->hour() && had->minute() == time->minute()
                                          : had.has_value() == time.has_value();
        if (!sameTime)
            edited.dueDate = DueTime::atTime(edited.dueDate, time, zone);
    }
    if (draft.contains("reminder")) {
        const int reminder = draft.value("reminder").toInt();
        edited.notificationEnabled = reminder >= 0;
        if (reminder >= 0)
            edited.notifyBefore = reminder;
    }
    const int fallback = m_store->reminderSettings().defaultReminder;
    if (current
        && (edited.dueDate != current->dueDate
            || ReminderOffset::effective(edited, fallback) != ReminderOffset::effective(*current, fallback))) {
        edited.notificationSent = false;
        edited.lastNotificationAt = {};
        edited.snoozedUntil = {};
    }
    if (draft.contains("snoozeMinutes")) {
        const int snoozeMins = draft.value("snoozeMinutes", -1).toInt();
        if (snoozeMins == 0)
            edited.snoozedUntil = {};
        else if (snoozeMins > 0)
            edited.snoozedUntil = m_store->currentTime().addSecs(qint64(snoozeMins) * 60);
    }

    static const QStringList repeats{QStringLiteral("none"), QStringLiteral("daily"), QStringLiteral("weekly"),
                                     QStringLiteral("monthly")};
    const QString recurrence = draft.value("recurrence").toString();
    if (repeats.contains(recurrence))
        edited.recurrence = recurrence;

    QList<Subtask> subtasks;
    for (const QVariant &row : draft.value("subtasks").toList()) {
        const QVariantMap subtask = row.toMap();
        const QString title = subtask.value("title").toString().trimmed();
        if (title.isEmpty())
            continue;
        const QString subtaskId = subtask.value("id").toString();
        subtasks << Subtask{subtaskId.isEmpty() ? newId() : subtaskId, title, subtask.value("completed").toBool()};
    }
    const QString typedSubtask = draft.value("typedSubtask").toString().trimmed();
    if (!typedSubtask.isEmpty() && subtasks.size() < 50)
        subtasks << Subtask{newId(), typedSubtask, false};
    if (subtasks.size() > 50)
        return tr("A task can have 50 subtasks at most");
    for (const Subtask &subtask : subtasks)
        if (subtask.title.size() > 100)
            return tr("A subtask can be 100 characters at most");
    edited.subtasks = subtasks;

    if (draft.contains("estimate")) {
        const QString typed = draft.value("estimate").toString().trimmed();
        bool whole = false;
        const int minutes = typed.toInt(&whole);
        if (typed.isEmpty())
            edited.estimatedMinutes.reset();
        else if (!whole || minutes < 1 || minutes > 10080)
            return tr("An estimate runs from 1 to 10,080 minutes (one week)");
        else
            edited.estimatedMinutes = minutes;
    }

    QStringList picked;
    for (const QVariant &entry : draft.value("blockers").toList())
        picked << (entry.typeId() == QMetaType::QString ? entry.toString() : entry.toMap().value("id").toString());
    const bool said = draft.contains("blockers");
    QStringList blockers;
    if (current) {
        for (const QString &had : current->dependencies)
            if ((!said || !m_store->task(had) || picked.contains(had)) && !blockers.contains(had))
                blockers << had;
    }
    for (const QString &added : picked) {
        if (blockers.contains(added))
            continue;
        const auto blocker = m_store->task(added);
        if (!blocker)
            return tr("A task picked as a blocker is no longer here");
        if (current && DependencyGraph::wouldCreateCycle(m_store->tasks(), current->id, added))
            return tr("\"%1\" waits for this task, so this one can't wait for it").arg(blocker->title);
        blockers << added;
    }
    if (blockers.size() > 50)
        return tr("A task can be blocked by 50 others at most");
    edited.dependencies = blockers;
    return {};
}

QString Backend::createTask(const QVariantMap &draft) {
    if (!m_store->isOpen())
        return storeProblem();
    Task fresh;
    const QString err = populateFromDraft(fresh, nullptr, draft);
    if (!err.isEmpty())
        return err;
    const auto added = m_store->add(fresh);
    if (!added)
        return tr("This task could not be saved");
    record(std::nullopt, added);
    select(added->id);
    return {};
}

QString Backend::save(const QString &id, const QVariantMap &draft) {
    const auto current = m_store->task(id);
    if (!current)
        return tr("This task is no longer here");
    Task edited = *current;
    const QString err = populateFromDraft(edited, &*current, draft);
    if (!err.isEmpty())
        return err;

    const auto stored = m_store->update(edited);
    if (!stored)
        return tr("This task could not be saved");
    record(current, stored);
    return {};
}

QVariantList Backend::blockerChoices(const QString &taskId, const QStringList &chosen, const QString &query) const {
    const QString wanted = query.trimmed();
    if (wanted.isEmpty())
        return {};
    // Tasks still to do first: those are the ones that hold anything up.
    QVariantList choices;
    for (const bool completed : {false, true})
        for (const Task &task : m_store->tasks()) {
            if (choices.size() >= 6)
                return choices;
            if (task.completed != completed || task.id == taskId || task.savedAt.isValid()
                || chosen.contains(task.id) || !task.title.contains(wanted, Qt::CaseInsensitive))
                continue;
            choices << QVariantMap{{"id", task.id},
                                   {"title", task.title},
                                   {"completed", task.completed},
                                   {"cycle", DependencyGraph::wouldCreateCycle(m_store->tasks(), taskId, task.id)}};
        }
    return choices;
}

QString Backend::describeDue(const QString &date, const QString &time, const QString &) const {
    const QDate day = QDate::fromString(date.trimmed(), Qt::ISODate);
    if (!day.isValid())
        return {};
    const QLocale locale;
    const QString written = locale.toString(day, QLocale::LongFormat);
    const QTime clock = QTime::fromString(time.trimmed(), QStringLiteral("H:mm"));
    if (!clock.isValid())
        return written;
    return tr("%1 at %2").arg(written, locale.toString(clock, QLocale::ShortFormat));
}

QString Backend::shiftDate(const QString &date, int days) const {
    const QDate day = QDate::fromString(date.trimmed(), Qt::ISODate);
    return (day.isValid() ? day.addDays(days) : m_today).toString(Qt::ISODate);
}

std::optional<QDateTime> Backend::parseEditorDue(const QDateTime &existing, const QString &dateText,
                                                 const QString &timeText, QString *problemOut) const {
    if (problemOut)
        problemOut->clear();
    const QString dText = dateText.trimmed();
    const QString tText = timeText.trimmed();
    if (dText.isEmpty()) {
        if (!tText.isEmpty()) {
            if (problemOut)
                *problemOut = tr("A time needs a date to go with it");
            return std::nullopt;
        }
        return QDateTime();
    }
    const QDate date = QDate::fromString(dText, Qt::ISODate);
    if (!date.isValid()) {
        if (problemOut)
            *problemOut = tr("Write the date as year-month-day, like 2026-12-31");
        return std::nullopt;
    }
    std::optional<QTime> time;
    if (!tText.isEmpty()) {
        time = QTime::fromString(tText, QStringLiteral("H:mm"));
        if (!time->isValid()) {
            if (problemOut)
                *problemOut = tr("Write the time on the 24-hour clock, like 14:30");
            return std::nullopt;
        }
    }
    const QTimeZone zone = m_store->timeZone();
    QDateTime out = existing;
    if (!out.isValid() || DueTime::dateOf(out, zone) != date)
        out = DueTime::onDate(out, date, zone);
    const auto had = DueTime::timeOf(out, zone);
    const bool sameTime = had && time ? had->hour() == time->hour() && had->minute() == time->minute()
                                      : had.has_value() == time.has_value();
    if (!sameTime)
        out = DueTime::atTime(out, time, zone);
    return out;
}

void Backend::duplicateTask(const QString &id) {
    const auto current = m_store->task(id);
    if (!current) {
        emit notice(tr("Select a task to duplicate first."));
        return;
    }
    const QString copyTitle = tr("Copy of %1").arg(current->title).left(80);
    const auto added = m_store->duplicate(id, copyTitle);
    if (!added) {
        emit problem(tr("This task could not be duplicated"));
        return;
    }
    record(std::nullopt, added);
    select(added->id);
    emit notice(tr("Duplicated \"%1\". Ctrl+Z removes the copy.").arg(current->title));
}

void Backend::eraseLocalData() {
    if (!m_store->eraseAllData()) {
        emit problem(tr("Local data could not be erased"));
        return;
    }
    m_history.clear();
    m_undone = 0;
    emit historyChanged();
    select({});
    setInspectedId({});
    emit notice(tr("Erased all tasks and views on this device."));
}

void Backend::moveToSaved(const QString &id) {
    const auto current = m_store->task(id);
    if (!current) {
        emit notice(tr("Select a task to save for later first."));
        return;
    }
    if (current->savedAt.isValid())
        return;
    switch (SavedPlacement::refusal(*current)) {
    case SavedPlacement::Refusal::Completed:
        emit notice(tr("Only an incomplete task can be moved to Saved."));
        return;
    case SavedPlacement::Refusal::TimerRunning:
        emit notice(tr("Stop the timer on \"%1\" before moving it to Saved.").arg(current->title));
        return;
    case SavedPlacement::Refusal::None:
        break;
    }
    const auto saved = m_store->moveToSaved(id);
    if (!saved) {
        emit problem(tr("This task could not be moved to Saved"));
        return;
    }
    record(current, saved);
    emit notice(tr("Moved \"%1\" to Saved. Ctrl+Z brings it back.").arg(current->title));
}

QString Backend::saveSavedNotes(const QString &id, const QString &notes) {
    const auto current = m_store->task(id);
    if (!current || !current->savedAt.isValid())
        return tr("This saved item is no longer here");
    const QString trimmed = notes.trimmed();
    if (trimmed.size() > 600)
        return tr("A note can be 600 characters at most");
    if (trimmed == current->description)
        return {};
    const auto stored = m_store->updateSavedNotes(id, trimmed);
    if (!stored)
        return tr("This saved item could not be updated");
    record(current, stored);
    return {};
}

QString Backend::returnSavedToMatrix(const QString &id, int quadrant, const QString &dueDate, const QString &dueTime) {
    const auto current = m_store->task(id);
    if (!current || !current->savedAt.isValid())
        return tr("This saved item is no longer here");
    if (quadrant < 0 || quadrant > 3)
        return tr("Choose a quadrant first");
    QString dueProblem;
    const auto parsedDue = parseEditorDue(current->dueDate, dueDate, dueTime, &dueProblem);
    if (!parsedDue.has_value())
        return dueProblem;
    const auto stored = m_store->returnToMatrix(id, static_cast<Quadrant>(quadrant), *parsedDue);
    if (!stored)
        return tr("This item could not be returned to the matrix");
    record(current, stored);
    select(stored->id);
    emit notice(tr("Returned \"%1\" to the matrix. Ctrl+Z puts it back.").arg(stored->title));
    return {};
}

void Backend::setEscalationWindow(int days) {
    const int normalized = Escalation::normalizeWindowSetting(days);
    if (m_store->escalationWindow() == normalized)
        return;
    m_store->setEscalationWindow(normalized);
    emit escalationWindowChanged();
    refresh();
}

void Backend::markUrgent(const QString &id) {
    const auto current = m_store->task(id);
    if (!current || current->completed || current->savedAt.isValid())
        return;
    if (current->urgent) {
        emit notice(tr("\"%1\" is already marked urgent.").arg(current->title));
        return;
    }
    const Quadrant target = current->important ? Quadrant::DoFirst : Quadrant::Delegate;
    const auto stored = m_store->setQuadrant(id, target);
    if (!stored)
        return;
    record(current, stored);
    select(stored->id);
    emit notice(tr("Marked \"%1\" urgent. Ctrl+Z moves it back.").arg(current->title));
}

int Backend::editorEscalationTarget(int quadrant, const QString &dueDate, bool completed, bool saved) const {
    if (quadrant < 0 || quadrant > 3)
        return -1;
    const QDate day = QDate::fromString(dueDate.trimmed(), Qt::ISODate);
    if (!day.isValid())
        return -1;
    const QTimeZone zone = m_store->timeZone();
    const QDateTime due = DueTime::onDate(QDateTime(), day, zone);
    const auto target = Escalation::editorTarget(static_cast<Quadrant>(quadrant), due, completed, saved,
                                                 m_store->currentTime(),
                                                 Escalation::windowDaysForSetting(m_store->escalationWindow()), zone);
    return target.has_value() ? static_cast<int>(Escalation::targetQuadrant(*target)) : -1;
}

QVariantList Backend::todayPicks() const {
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const TopThree::Picks picks = TopThree::todaysPicks(m_store->tasks(), now, zone);
    QVariantList out;
    for (int i = 0; i < picks.picks.size(); ++i) {
        const auto t = m_store->task(picks.picks[i]);
        if (!t)
            continue;
        int dueDays = 0;
        int dueMinutes = -1;
        if (t->dueDate.isValid()) {
            dueDays = static_cast<int>(m_today.daysTo(DueTime::dateOf(t->dueDate, zone)));
            if (const auto tm = DueTime::timeOf(t->dueDate, zone))
                dueMinutes = tm->hour() * 60 + tm->minute();
        }
        out << QVariantMap{{"id", t->id},
                           {"title", t->title},
                           {"quadrant", static_cast<int>(t->quadrant())},
                           {"rank", t->focusRank.value_or(i + 1)},
                           {"hasDue", t->dueDate.isValid()},
                           {"dueDays", dueDays},
                           {"dueMinutes", dueMinutes},
                           {"tags", t->tags}};
    }
    return out;
}

bool Backend::todayHasFreeSlot() const {
    return TopThree::nextRank(m_store->tasks(), m_store->currentTime(), m_store->timeZone()).has_value();
}

bool Backend::todayNeedsTidy() const {
    return !m_tidyDismissed
           && TopThree::todaysPicks(m_store->tasks(), m_store->currentTime(), m_store->timeZone()).needsTidy;
}

QVariantMap Backend::todayCarryOver() const {
    if (!todayHasFreeSlot())
        return {};
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const TopThree::CarryOver offer = TopThree::carryOver(m_store->tasks(), now, zone);
    if (!offer.fromDate.has_value() || offer.ids.isEmpty())
        return {};
    QVariantList tasks;
    for (const QString &id : offer.ids) {
        if (const auto t = m_store->task(id)) {
            tasks << QVariantMap{{"id", t->id},
                                 {"title", t->title},
                                 {"quadrant", static_cast<int>(t->quadrant())}};
        }
    }
    if (tasks.isEmpty())
        return {};
    return {{"fromDate", *offer.fromDate}, {"tasks", tasks}};
}

QString Backend::todayCarryOverLabel(const QString &) const {
    if (!todayHasFreeSlot())
        return {};
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const TopThree::CarryOver offer = TopThree::carryOver(m_store->tasks(), now, zone);
    if (!offer.fromDate.has_value())
        return {};
    const QString today = TopThree::localDate(now, zone);
    const auto back = TopThree::daysBetween(*offer.fromDate, today);
    if (!back.has_value())
        return {};
    if (*back <= 1)
        return tr("From yesterday");
    if (*back >= TopThree::carryOverDays)
        return tr("From a week ago");
    const auto date = TopThree::parseStrictDate(*offer.fromDate);
    if (!date.has_value())
        return {};
    return tr("From %1").arg(QLocale().dayName(date->dayOfWeek(), QLocale::LongFormat));
}

QVariantList Backend::todaySuggestions() const {
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    QSet<QString> carried;
    if (todayHasFreeSlot()) {
        const TopThree::CarryOver offer = TopThree::carryOver(m_store->tasks(), now, zone);
        for (const QString &id : offer.ids)
            carried.insert(id);
    }
    const QStringList suggested = TopThree::suggest(
        m_store->tasks(), now, Escalation::windowDaysForSetting(m_store->escalationWindow()), zone);
    QVariantList out;
    for (const QString &id : suggested) {
        if (carried.contains(id))
            continue;
        const auto t = m_store->task(id);
        if (!t)
            continue;
        const int dueDays = t->dueDate.isValid() ? static_cast<int>(m_today.daysTo(DueTime::dateOf(t->dueDate, zone)))
                                                 : 0;
        out << QVariantMap{{"id", t->id},
                           {"title", t->title},
                           {"quadrant", static_cast<int>(t->quadrant())},
                           {"hasDue", t->dueDate.isValid()},
                           {"dueDays", dueDays}};
        if (out.size() >= TopThree::maxPicks)
            break;
    }
    return out;
}

bool Backend::isPickedForToday(const QString &id) const {
    const TopThree::Picks picks = TopThree::todaysPicks(m_store->tasks(), m_store->currentTime(), m_store->timeZone());
    return picks.picks.contains(id);
}

void Backend::addToToday(const QString &id) {
    const auto current = m_store->task(id);
    if (!current || current->completed || current->savedAt.isValid())
        return;
    if (isPickedForToday(id))
        return;
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const auto rank = TopThree::nextRank(m_store->tasks(), now, zone);
    if (!rank.has_value()) {
        emit notice(tr("Today already has three tasks. Remove one first."));
        return;
    }
    const auto stored = m_store->setFocus(id, TopThree::localDate(now, zone), *rank);
    if (!stored)
        return;
    record(current, stored);
    emit notice(tr("Added \"%1\" to today.").arg(current->title));
}

void Backend::removeFromToday(const QString &id) {
    const auto current = m_store->task(id);
    if (!current || (!current->focusDate.has_value() && !current->focusRank.has_value()))
        return;
    const auto stored = m_store->setFocus(id, std::nullopt, std::nullopt);
    if (!stored)
        return;
    record(current, stored);
    emit notice(tr("Removed \"%1\" from today.").arg(current->title));
}

void Backend::toggleTodayPick(const QString &id) {
    const auto current = m_store->task(id);
    if (!current) {
        emit notice(tr("Select a task first."));
        return;
    }
    if (current->completed || current->savedAt.isValid()) {
        emit notice(tr("Only an active task in the matrix can be picked for today."));
        return;
    }
    if (isPickedForToday(id))
        removeFromToday(id);
    else
        addToToday(id);
}

void Backend::moveTodayPick(const QString &id, int delta) {
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const TopThree::Picks picks = TopThree::todaysPicks(m_store->tasks(), now, zone);
    if (picks.needsTidy)
        return;
    const qsizetype idx = picks.picks.indexOf(id);
    const qsizetype otherIdx = idx + delta;
    if (idx < 0 || otherIdx < 0 || otherIdx >= picks.picks.size())
        return;
    const auto mine = m_store->task(id);
    const auto other = m_store->task(picks.picks[otherIdx]);
    if (!mine || !other)
        return;
    const auto storedMine = m_store->setFocus(mine->id, mine->focusDate, other->focusRank);
    const auto storedOther = m_store->setFocus(other->id, other->focusDate, mine->focusRank);
    if (storedMine && storedOther)
        record(Step{{mine, storedMine}, {other, storedOther}});
}

void Backend::tidyToday() {
    const QList<TopThree::Write> writes = TopThree::tidy(m_store->tasks(), m_store->currentTime(), m_store->timeZone());
    if (writes.isEmpty())
        return;
    Step step;
    for (const TopThree::Write &w : writes) {
        const auto before = m_store->task(w.id);
        if (!before)
            continue;
        if (const auto after = m_store->setFocus(w.id, w.focusDate, w.focusRank))
            step << Change{before, after};
    }
    if (!step.isEmpty())
        record(step);
}

void Backend::dismissTodayTidy() {
    if (m_tidyDismissed)
        return;
    m_tidyDismissed = true;
    emit tasksChanged();
}

int Backend::sweepCandidateCount() const {
    return static_cast<int>(WeeklySweep::cards(m_store->tasks(), m_store->currentTime(),
                                               Escalation::windowDaysForSetting(m_store->escalationWindow()),
                                               m_store->timeZone())
                                .size());
}

bool Backend::sweepEntryShown() const {
    const int count = sweepCandidateCount();
    return WeeklySweep::entryShown(m_store->lastSweptAt(), count, m_store->currentTime(), m_store->timeZone());
}

void Backend::settleSweep() {
    if (!m_sweep.has_value())
        return;
    const QList<WeeklySweep::Card> live = WeeklySweep::cards(
        m_store->tasks(), m_store->currentTime(), Escalation::windowDaysForSetting(m_store->escalationWindow()),
        m_store->timeZone());
    QSet<QString> qualifying;
    for (const WeeklySweep::Card &c : live)
        qualifying.insert(c.id);
    m_sweep->settle(qualifying);
    if (m_sweep->reachedEnd())
        m_store->setLastSweptAt(m_store->currentTime());
}

void Backend::advanceSweep() {
    if (!m_sweep.has_value())
        return;
    m_sweep->advance();
    settleSweep();
    emit sweepChanged();
}

void Backend::startSweep() {
    const QList<WeeklySweep::Card> cards = WeeklySweep::cards(
        m_store->tasks(), m_store->currentTime(), Escalation::windowDaysForSetting(m_store->escalationWindow()),
        m_store->timeZone());
    m_sweep.emplace(cards);
    settleSweep();
    emit sweepChanged();
}

void Backend::skipSweepCard() {
    advanceSweep();
}

void Backend::finishSweep() {
    m_store->setLastSweptAt(m_store->currentTime());
    m_sweep.reset();
    emit sweepChanged();
}

void Backend::closeSweep() {
    if (m_sweep.has_value() && m_sweep->reachedEnd())
        m_store->setLastSweptAt(m_store->currentTime());
    m_sweep.reset();
    emit sweepChanged();
}

QVariantMap Backend::sweepCard() const {
    if (!m_sweep.has_value())
        return {{"open", false}};
    if (m_sweep->isFinished()) {
        return {{"open", true},
                {"finished", true},
                {"positionIndex", m_sweep->total()},
                {"positionTotal", m_sweep->total()},
                {"offersTopThree", SweepSession::offersTopThree(todayHasFreeSlot())}};
    }
    const auto card = m_sweep->current();
    const auto t = card.has_value() ? m_store->task(card->id) : std::nullopt;
    if (!t.has_value()) {
        return {{"open", true},
                {"finished", true},
                {"positionIndex", m_sweep->total()},
                {"positionTotal", m_sweep->total()},
                {"offersTopThree", SweepSession::offersTopThree(todayHasFreeSlot())}};
    }
    const QTimeZone zone = m_store->timeZone();
    QString dueDate, dueTime;
    int dueDays = 0;
    int dueMinutes = -1;
    if (t->dueDate.isValid()) {
        dueDate = DueTime::dateOf(t->dueDate, zone).toString(Qt::ISODate);
        dueDays = static_cast<int>(m_today.daysTo(DueTime::dateOf(t->dueDate, zone)));
        if (const auto tm = DueTime::timeOf(t->dueDate, zone)) {
            dueTime = tm->toString(QStringLiteral("HH:mm"));
            dueMinutes = tm->hour() * 60 + tm->minute();
        }
    }
    return {{"open", true},
            {"finished", false},
            {"positionIndex", m_sweep->index() + 1},
            {"positionTotal", m_sweep->total()},
            {"offersTopThree", false},
            {"id", t->id},
            {"title", t->title},
            {"note", t->description},
            {"quadrant", static_cast<int>(t->quadrant())},
            {"urgent", t->urgent},
            {"saved", t->savedAt.isValid()},
            {"reason", WeeklySweep::reasonId(card->reason)},
            {"hasDue", t->dueDate.isValid()},
            {"dueDays", dueDays},
            {"dueMinutes", dueMinutes},
            {"dueDate", dueDate},
            {"dueTime", dueTime},
            {"tags", t->tags}};
}

void Backend::sweepComplete() {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return;
    const QString id = m_sweep->current()->id;
    toggleCompleted(id);
    advanceSweep();
}

void Backend::sweepMarkUrgent() {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return;
    const QString id = m_sweep->current()->id;
    markUrgent(id);
    advanceSweep();
}

void Backend::sweepMoveToQuadrant(int quadrant) {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return;
    const QString id = m_sweep->current()->id;
    moveToQuadrant(id, quadrant);
    advanceSweep();
}

void Backend::sweepMoveToSaved() {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return;
    const auto current = m_store->task(m_sweep->current()->id);
    if (!current || !SavedPlacement::canSave(*current)) {
        if (current)
            moveToSaved(current->id);
        return;
    }
    moveToSaved(current->id);
    advanceSweep();
}

QString Backend::sweepSetDueDate(const QString &dueDate, const QString &dueTime) {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return {};
    const auto current = m_store->task(m_sweep->current()->id);
    if (!current)
        return tr("This task is no longer here");
    if (dueDate.trimmed().isEmpty())
        return tr("Write the date as year-month-day, like 2026-12-31");
    QString dueProblem;
    const auto parsed = parseEditorDue(current->dueDate, dueDate, dueTime, &dueProblem);
    if (!parsed.has_value())
        return dueProblem;
    Task edited = *current;
    edited.dueDate = *parsed;
    if (edited.dueDate != current->dueDate) {
        edited.notificationSent = false;
        edited.lastNotificationAt = {};
        edited.snoozedUntil = {};
    }
    const auto stored = m_store->update(edited);
    if (!stored)
        return tr("This task could not be saved");
    record(current, stored);
    advanceSweep();
    return {};
}

QString Backend::sweepReturnToMatrix(int quadrant, const QString &dueDate, const QString &dueTime) {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return {};
    const QString err = returnSavedToMatrix(m_sweep->current()->id, quadrant, dueDate, dueTime);
    if (err.isEmpty())
        advanceSweep();
    return err;
}

void Backend::sweepDelete() {
    if (!m_sweep.has_value() || m_sweep->isFinished())
        return;
    const QString id = m_sweep->current()->id;
    remove(id);
    advanceSweep();
}

void Backend::setSweepReminderEnabled(bool on) {
    WeeklySweep::Reminder rem = m_store->sweepReminder();
    if (rem.enabled == on)
        return;
    rem.enabled = on;
    m_store->setSweepReminder(rem);
    emit sweepReminderChanged();
    checkSweepReminder();
}

void Backend::setSweepReminderWeekday(int weekday) {
    WeeklySweep::Reminder rem = m_store->sweepReminder();
    const int clamped = std::clamp(weekday, 1, 7);
    if (rem.weekday == clamped)
        return;
    rem.weekday = clamped;
    m_store->setSweepReminder(rem);
    emit sweepReminderChanged();
    checkSweepReminder();
}

QString Backend::sweepReminderTime() const {
    const WeeklySweep::Reminder rem = m_store->sweepReminder();
    return QTime(rem.hour, rem.minute).toString(QStringLiteral("HH:mm"));
}

QString Backend::setSweepReminderTime(const QString &hhmm) {
    const QTime parsed = QTime::fromString(hhmm.trimmed(), QStringLiteral("H:mm"));
    if (!parsed.isValid())
        return tr("Write the time on the 24-hour clock, like 09:00");
    WeeklySweep::Reminder rem = m_store->sweepReminder();
    if (rem.hour == parsed.hour() && rem.minute == parsed.minute())
        return {};
    rem.hour = parsed.hour();
    rem.minute = parsed.minute();
    m_store->setSweepReminder(rem);
    emit sweepReminderChanged();
    checkSweepReminder();
    return {};
}

void Backend::armSweepReminder() {
    m_sweepTimer.stop();
    const WeeklySweep::Reminder rem = m_store->sweepReminder();
    if (!rem.enabled)
        return;
    const QDateTime now = m_store->currentTime();
    const QDateTime next = WeeklySweep::nextReminder(rem, now, m_store->timeZone());
    if (!next.isValid())
        return;
    const qint64 waitMs = std::clamp<qint64>(now.msecsTo(next) + 250, 1000, 1000LL * 3600 * 24 * 14);
    m_sweepTimer.start(static_cast<int>(waitMs));
}

void Backend::checkSweepReminder() {
    m_sweepTimer.stop();
    const WeeklySweep::Reminder rem = m_store->sweepReminder();
    if (!rem.enabled)
        return;
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    // Fires while GSD is open within an hour after the scheduled slot, at most
    // once per slot, and only when at least one task needs a sweep decision.
    const QDateTime recent = WeeklySweep::nextReminder(rem, now.addSecs(-3600), zone);
    if (recent.isValid() && recent <= now) {
        const QString slotKey = QString::number(recent.toMSecsSinceEpoch());
        if (m_store->setting(QStringLiteral("weeklySweep.reminderFired")) != slotKey) {
            m_store->setSetting(QStringLiteral("weeklySweep.reminderFired"), slotKey);
            if (const int count = sweepCandidateCount(); count > 0) {
                if (m_notifier) {
                    m_notifier->show(QStringLiteral("__weekly_sweep__"),
                                     tr("Weekly sweep"),
                                     tr("%Ln tasks need a decision in your weekly sweep.", "", count),
                                     {{QStringLiteral("sweep"), tr("Start sweep")}});
                }
                emit notice(tr("Weekly sweep: %Ln tasks need a decision.", "", count));
            }
        }
    }
    armSweepReminder();
}

void Backend::setDashboardWindow(int days) {
    if (days != 7 && days != 30 && days != 90)
        return;
    if (m_dashboardWindow == days)
        return;
    m_dashboardWindow = days;
    emit dashboardChanged();
}

QVariantMap Backend::dashboardStats() const {
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    const Analytics::DashboardStats s = Analytics::compute(m_store->tasks(), m_dashboardWindow, now, zone);

    QVariantList trend;
    for (const Analytics::TrendPoint &pt : s.trend) {
        trend << QVariantMap{{"day", pt.day.toString(Qt::ISODate)},
                             {"created", pt.created},
                             {"completed", pt.completed}};
    }
    QVariantList quadrants;
    for (int i = 0; i < 4; ++i) {
        const Analytics::QuadrantStat &qs = s.quadrantStats[i];
        quadrants << QVariantMap{{"quadrant", i},
                                 {"active", qs.active()},
                                 {"completed", qs.completed},
                                 {"total", qs.total},
                                 {"ratePercent", Analytics::percentInt(qs.completionRate())},
                                 {"minutes", s.minutesByQuadrant[i]}};
    }
    QVariantList tags;
    for (const Analytics::TagStat &ts : s.topTags) {
        tags << QVariantMap{{"tag", ts.tag},
                            {"count", ts.count},
                            {"completed", ts.completed},
                            {"ratePercent", Analytics::percentInt(ts.completionRate())}};
    }
    QVariantList upcoming;
    for (const Task &t : s.upcoming) {
        const int dueDays = static_cast<int>(m_today.daysTo(DueTime::dateOf(t.dueDate, zone)));
        upcoming << QVariantMap{{"id", t.id},
                                {"title", t.title},
                                {"quadrant", static_cast<int>(t.quadrant())},
                                {"dueDate", DueTime::dateOf(t.dueDate, zone).toString(Qt::ISODate)},
                                {"dueDays", dueDays}};
    }

    QVariantList last7;
    for (const bool activeDay : s.last7Days)
        last7 << activeDay;

    return {{"active", s.active},
            {"completed", s.completed},
            {"total", s.active + s.completed},
            {"ratePercent", Analytics::percentInt(s.completionRate)},
            {"trackedMinutes", s.trackedTotalMinutes},
            {"estimatedMinutes", s.estimatedTotalMinutes},
            {"overdueCount", s.overdueCount},
            {"dueTodayCount", s.dueTodayCount},
            {"dueThisWeekCount", s.dueThisWeekCount},
            {"noDueDateCount", s.noDueDateCount},
            {"completedToday", s.completedToday},
            {"completedThisWeek", s.completedThisWeek},
            {"currentStreak", s.currentStreak},
            {"longestStreak", s.longestStreak},
            {"last7Days", last7},
            {"trend", trend},
            {"quadrants", quadrants},
            {"topTags", tags},
            {"upcoming", upcoming}};
}

QVariantMap Backend::storageSummary() const {
    int activeTasks = 0;
    int savedTasks = 0;
    int completedTasks = 0;
    for (const Task &task : m_store->tasks()) {
        if (task.savedAt.isValid())
            ++savedTasks;
        else if (task.completed)
            ++completedTasks;
        else
            ++activeTasks;
    }
    const int archivedTasks = static_cast<int>(m_store->archived().size());
    const int trashedTasks = static_cast<int>(m_store->trashed().size());
    const int totalTasks = static_cast<int>(m_store->tasks().size()) + archivedTasks + trashedTasks;
    const qsizetype bytes = totalTasks > 0 ? BackupFile::write(m_store->backup(), m_store->currentTime()).size() : 0;
    const QString kb = QLocale().toString(static_cast<double>(bytes) / 1024.0, 'f', 1);
    return {{"activeTasks", activeTasks},
            {"savedTasks", savedTasks},
            {"completedTasks", completedTasks},
            {"archivedTasks", archivedTasks},
            {"trashedTasks", trashedTasks},
            {"totalTasks", totalTasks},
            {"estimatedBytes", static_cast<qint64>(bytes)},
            {"estimatedKb", kb}};
}

void Backend::toggleSubtask(const QString &taskId, const QString &subtaskId) {
    const auto current = m_store->task(taskId);
    if (!current)
        return;
    Task edited = *current;
    bool found = false;
    for (Subtask &sub : edited.subtasks) {
        if (sub.id == subtaskId) {
            sub.completed = !sub.completed;
            found = true;
            break;
        }
    }
    if (!found)
        return;
    if (const auto stored = m_store->update(edited))
        record(current, stored);
}

void Backend::setInspectedId(const QString &id) {
    if (m_inspectedId == id)
        return;
    m_inspectedId = id;
    emit inspectedTaskChanged();
}

QVariantMap Backend::inspectedTask() const {
    if (m_inspectedId.isEmpty())
        return {};
    const auto current = m_store->task(m_inspectedId);
    if (!current)
        return {};
    const QDateTime now = m_store->currentTime();
    const QTimeZone zone = m_store->timeZone();
    QString dueDateText, dueTimeText;
    int dueDays = 0;
    if (current->dueDate.isValid()) {
        dueDateText = DueTime::dateOf(current->dueDate, zone).toString(Qt::ISODate);
        dueDays = static_cast<int>(m_today.daysTo(DueTime::dateOf(current->dueDate, zone)));
        if (const auto tm = DueTime::timeOf(current->dueDate, zone))
            dueTimeText = tm->toString(QStringLiteral("HH:mm"));
    }
    QVariantList subtasks;
    int subtasksDone = 0;
    for (const Subtask &sub : current->subtasks) {
        if (sub.completed)
            ++subtasksDone;
        subtasks << QVariantMap{{"id", sub.id}, {"title", sub.title}, {"completed", sub.completed}};
    }
    QVariantList dependencies;
    for (const QString &depId : current->dependencies) {
        if (const auto dep = m_store->task(depId)) {
            dependencies << QVariantMap{{"id", dep->id},
                                        {"title", dep->title},
                                        {"completed", dep->completed},
                                        {"available", true}};
        } else {
            dependencies << QVariantMap{{"id", depId},
                                        {"title", tr("Unavailable task")},
                                        {"completed", false},
                                        {"available", false}};
        }
    }
    QStringList blocking;
    for (const Task &waiting : DependencyGraph::blocking(m_store->tasks(), *current))
        blocking << waiting.title;
    const Escalation::Result esc = Escalation::evaluate(
        *current, now, Escalation::windowDaysForSetting(m_store->escalationWindow()), zone);
    const int offset = ReminderOffset::effective(*current, m_store->reminderSettings().defaultReminder);
    double runningSinceMs = 0.0;
    if (const auto since = TimeTracking::runningSince(*current))
        runningSinceMs = static_cast<double>(since->toMSecsSinceEpoch());
    const double snoozedMs = current->snoozedUntil.isValid() && current->snoozedUntil > now && !current->completed
                                 ? static_cast<double>(current->snoozedUntil.toMSecsSinceEpoch())
                                 : 0.0;

    return {{"id", current->id},
            {"title", current->title},
            {"note", current->description},
            {"links", CaptureParser::parse(current->description).urls},
            {"quadrant", static_cast<int>(current->quadrant())},
            {"urgent", current->urgent},
            {"important", current->important},
            {"completed", current->completed},
            {"saved", current->savedAt.isValid()},
            {"tags", current->tags},
            {"hasDue", current->dueDate.isValid()},
            {"dueDate", dueDateText},
            {"dueTime", dueTimeText},
            {"dueDays", dueDays},
            {"recurrence", current->recurrence},
            {"reminderText", current->notificationEnabled ? reminderLabel(offset) : reminderLabel(-1)},
            {"snoozedUntilMs", snoozedMs},
            {"subtasks", subtasks},
            {"subtasksDone", subtasksDone},
            {"dependencies", dependencies},
            {"blocking", blocking},
            {"estimateMinutes", current->estimatedMinutes.value_or(0)},
            {"trackedMinutes", TimeTracking::spent(*current)},
            {"runningSinceMs", runningSinceMs},
            {"pickedForToday", isPickedForToday(current->id)},
            {"todayHasFreeSlot", todayHasFreeSlot()},
            {"escalating", esc.escalating},
            {"escalationTarget", esc.target.has_value() ? static_cast<int>(Escalation::targetQuadrant(*esc.target)) : -1}};
}

QString Backend::formatTaskDetails(const QString &id, const QString &) const {
    const auto current = m_store->task(id);
    if (!current)
        return {};
    const QLocale locale;
    const QTimeZone zone = m_store->timeZone();
    QStringList lines;
    lines << tr("Task: %1").arg(current->title) << QString();
    if (!current->description.isEmpty())
        lines << tr("Description:") << current->description << QString();
    lines << tr("Details:");
    lines << tr("Status: %1").arg(current->completed ? tr("Completed") : tr("To do"));
    const QString priority = current->urgent && current->important ? tr("Urgent and important")
                             : current->urgent                     ? tr("Urgent, not important")
                             : current->important                  ? tr("Important, not urgent")
                                                                   : tr("Neither");
    lines << tr("Priority: %1").arg(priority);
    if (current->dueDate.isValid()) {
        const QDate d = DueTime::dateOf(current->dueDate, zone);
        const QString dStr = locale.toString(d, QLocale::LongFormat);
        if (const auto t = DueTime::timeOf(current->dueDate, zone))
            lines << tr("Due: %1").arg(tr("%1 at %2").arg(dStr, locale.toString(*t, QLocale::ShortFormat)));
        else
            lines << tr("Due: %1").arg(dStr);
    }
    if (!current->tags.isEmpty())
        lines << tr("Tags: %1").arg(current->tags.join(QStringLiteral(", ")));
    if (!current->subtasks.isEmpty()) {
        lines << QString() << tr("Subtasks:");
        for (const Subtask &sub : current->subtasks)
            lines << QStringLiteral("  %1 %2").arg(sub.completed ? QStringLiteral("☑") : QStringLiteral("☐"), sub.title);
    }
    if (current->createdAt.isValid()) {
        lines << QString()
              << tr("Created: %1").arg(locale.toString(current->createdAt.toTimeZone(zone).date(), QLocale::ShortFormat));
    }
    return lines.join(QLatin1Char('\n'));
}

void Backend::copyText(const QString &text) {
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(text);
}

void Backend::copyTaskDetails(const QString &id) {
    const auto current = m_store->task(id);
    if (!current) {
        emit notice(tr("Select a task first."));
        return;
    }
    copyText(formatTaskDetails(id));
    emit notice(tr("Copied \"%1\" to the clipboard.").arg(current->title));
}

bool Backend::isValidShareEmail(const QString &email) const {
    const QString trimmed = email.trimmed();
    if (trimmed.isEmpty())
        return true;
    static const QRegularExpression pattern(QStringLiteral("^[^\\s@]+@[^\\s@]+\\.[^\\s@]+$"));
    return pattern.match(trimmed).hasMatch();
}

void Backend::setBusy(bool busy) {
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged();
}

QVariantMap Backend::pendingImport() const {
    if (!m_pending)
        return {};
    // What a Replace would do, worked out without doing it.
    const ImportPlan replaced = ImportPlanner::replace(m_store->contents(), *m_pending, m_store->currentTime());
    return {{"file", m_pendingName},
            {"tasks", static_cast<int>(m_pending->backup.tasks.size())},
            {"skipped", m_pending->skippedRows},
            {"views", static_cast<int>(m_pending->backup.smartViews.value_or(QList<SmartView>()).size())},
            {"settings", m_pending->backup.notificationSettings.has_value()
                             || m_pending->backup.archiveSettings.has_value()},
            {"removes", replaced.removed},
            {"replaceRefused", replaced.refused}};
}

void Backend::chooseImport() {
    if (m_busy)
        return;
    if (!m_store->isOpen())
        emit problem(storeProblem());
    else if (!m_picker)
        emit problem(tr("There is no file dialog to choose a backup with"));
    else
        m_picker->openBackup();
}

void Backend::chooseExport() {
    if (m_busy)
        return;
    if (!m_store->isOpen()) {
        emit problem(storeProblem());
        return;
    }
    if (!m_picker) {
        emit problem(tr("There is no file dialog to choose a backup with"));
        return;
    }
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString folder = QDir(documents).exists() ? documents : QDir::homePath();
    const QString day = m_store->currentTime().toLocalTime().date().toString(Qt::ISODate);
    m_picker->saveBackup(QUrl::fromLocalFile(folder + QStringLiteral("/gsd-backup-%1.json").arg(day)));
}

void Backend::readBackup(const QUrl &url) {
    if (m_busy)
        return;
    setBusy(true);
    const QString path = url.toLocalFile();
    const QDateTime now = m_store->currentTime();
    // A large backup takes a moment to read, so it is read off the window's
    // thread. The lock keeps the app alive until the answer is back, and it
    // is let go on the window's thread, with the answer.
    QPointer<Backend> self(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    QThreadPool::globalInstance()->start([self, path, now, lock = std::move(lock)]() mutable {
        QFile file(path);
        const bool readable = file.open(QIODevice::ReadOnly);
        BackupImport read;
        if (readable && file.size() > BackupFile::maxBytes)
            read.problem = BackupImport::Problem::TooLarge;
        else if (readable)
            read = BackupFile::read(file.readAll(), now);
        QMetaObject::invokeMethod(qApp, [self, path, readable, read, lock = std::move(lock)] {
            if (self)
                self->backupRead(path, readable, read);
        });
    });
}

void Backend::backupRead(const QString &path, bool readable, const BackupImport &file) {
    setBusy(false);
    if (!readable) {
        emit problem(tr("This file could not be read"));
    } else if (file.problem == BackupImport::Problem::TooLarge) {
        emit problem(tr("This file is too large to import: a backup can be 10 MB and 10,000 tasks at most"));
    } else if (file.problem == BackupImport::Problem::NotABackup) {
        emit problem(tr("This file is not a GSD backup"));
    } else {
        m_pending = file;
        m_pendingName = QFileInfo(path).fileName();
        emit pendingImportChanged();
    }
}

void Backend::cancelImport() {
    if (!m_pending)
        return;
    m_pending.reset();
    emit pendingImportChanged();
}

void Backend::applyImport(bool replace) {
    if (!m_pending)
        return;
    const BackupImport file = *m_pending;
    m_pending.reset();
    emit pendingImportChanged();

    bool applied = false;
    const ImportPlan plan = m_store->importBackup(file, replace, &applied);
    if (plan.refused) {
        emit problem(tr("Nothing in this file can be restored, so nothing was replaced"));
        return;
    }
    if (!applied) {
        emit problem(tr("The import could not be saved, so nothing was changed"));
        return;
    }
    // The steps before the import describe tasks that may be gone or renamed.
    m_history.clear();
    m_undone = 0;
    emit historyChanged();

    QStringList said{tr("%Ln tasks imported.", "", plan.imported)};
    if (file.skippedRows > 0)
        said << tr("%Ln rows could not be read and were left out.", "", file.skippedRows);
    if (replace && (file.backup.notificationSettings || file.backup.archiveSettings)) {
        // How this device reminds and archives came with the file. What
        // that sends to the archive goes at the next start or the next
        // day, not on the heels of the import.
        applyWake();
        emit remindersOnChanged();
        emit reminderSettingsChanged();
        emit archiveSettingsChanged();
        said << tr("Its settings were taken too.");
    }
    if (const qsizetype views = file.backup.smartViews.value_or(QList<SmartView>()).size(); views > 0)
        said << tr("%Ln smart views came with them.", "", static_cast<int>(views));
    emit notice(said.join(QLatin1Char(' ')));
}

void Backend::writeBackup(const QUrl &url) {
    if (m_busy)
        return;
    setBusy(true);
    const QString path = url.toLocalFile();
    const Backup backup = m_store->backup();
    const QDateTime now = m_store->currentTime();
    QPointer<Backend> self(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    QThreadPool::globalInstance()->start([self, path, backup, now, lock = std::move(lock)]() mutable {
        const QByteArray bytes = BackupFile::write(backup, now);
        // Written beside the target and moved into place, so a failure part
        // way never leaves half a backup, or half of the one it replaces.
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        const bool saved = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
        const QString error = saved ? QString() : file.errorString();
        const int count = static_cast<int>(backup.tasks.size());
        QMetaObject::invokeMethod(qApp, [self, path, saved, error, count, lock = std::move(lock)] {
            if (!self)
                return;
            self->setBusy(false);
            if (saved)
                emit self->notice(tr("%Ln tasks exported to %1.", "", count).arg(QFileInfo(path).fileName()));
            else
                emit self->problem(tr("The backup could not be saved: %1").arg(error));
            emit self->backupExported(saved);
        });
    });
}
