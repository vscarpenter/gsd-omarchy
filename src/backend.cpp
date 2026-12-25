#include "backend.h"

#include "dependencies.h"
#include "timetracking.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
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

} // namespace

Backend::Backend(TaskStore *store, FilePicker *picker, Notifier *notifier, WakeTimer *wake, QObject *parent)
    : QObject(parent), m_store(store), m_picker(picker), m_wake(notifier ? wake : nullptr) {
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
    m_today = m_store->today();
    refresh();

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

void Backend::refresh() {
    QList<Task> sorted[4];
    for (const Task &task : m_store->tasks()) {
        // A saved item is kept outside the matrix.
        if (task.savedAt.isValid() || (task.completed && !m_showCompleted))
            continue;
        sorted[static_cast<int>(task.quadrant())] << task;
    }

    // Where the selection sat, to land beside it should its task be gone.
    const int was = quadrantOf(m_selectedId);
    const int row = was < 0 ? -1 : m_lists[was].indexOf(m_selectedId);
    const int viewRow = m_viewList.indexOf(m_selectedId);

    // Counted over every task: a blocker may be hidden, or saved for later.
    const DependencyGraph::Counts links = DependencyGraph::counts(m_store->tasks());
    for (int i = 0; i < 4; ++i) {
        std::sort(sorted[i].begin(), sorted[i].end(), before);
        m_lists[i].setTasks(sorted[i], m_today, m_store->timeZone(), m_store->currentTime(), links);
    }
    QList<ShelfEntry> archive, trash;
    for (const ArchivedTask &archived : m_store->archived())
        archive << ShelfEntry{archived.task, archived.archivedAt};
    for (const DeletedTask &trashed : m_store->trashed())
        trash << ShelfEntry{trashed.task, trashed.deletedAt};
    m_archived.setEntries(archive, m_today, m_store->timeZone());
    m_trashed.setEntries(trash, m_today, m_store->timeZone());
    // The open view's list, should there be one. A view that was deleted
    // or replaced away closes.
    const auto open = smartView(m_viewId);
    if (!m_viewId.isEmpty() && !open) {
        m_viewId.clear();
        emit viewChanged();
    }
    m_viewList.setTasks(open ? SmartViews::list(open->criteria, m_store->tasks(), m_store->currentTime(),
                                                m_store->timeZone())
                             : QList<Task>(),
                        m_today, m_store->timeZone(), m_store->currentTime(), links);
    emit tasksChanged();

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

    // What the form does not show, a range of due dates from another app,
    // stays as it was.
    FilterCriteria &criteria = saved.criteria;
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

QString Backend::capture(const QString &text) {
    if (!m_store->isOpen())
        return storeProblem();
    const ParsedCapture parsed = CaptureParser::parse(text);
    if (parsed.title.isEmpty())
        return tr("Type a title first");
    if (parsed.title.size() > 80)
        return tr("A title can be 80 characters at most");
    Task draft;
    draft.title = parsed.title;
    draft.urgent = parsed.urgent;
    draft.important = parsed.important;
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
        if (task.completed || task.savedAt.isValid())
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
                               {"quadrant", static_cast<int>(found[i].quadrant())}};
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
    return {{"id", current->id},
            {"title", current->title},
            {"note", current->description},
            {"urgent", current->urgent},
            {"important", current->important},
            {"tags", current->tags.join(QStringLiteral(", "))},
            {"dueDate", dueDate},
            {"dueTime", dueTime},
            {"recurrence", current->recurrence},
            {"reminder", reminder},
            {"reminderOptions", reminderOptions},
            {"subtasks", subtasks},
            {"blockers", blockers},
            {"blocking", blocking},
            {"estimate", current->estimatedMinutes ? QString::number(*current->estimatedMinutes) : QString()},
            {"tracked", TimeTracking::spent(*current)},
            {"timed", !current->timeEntries.isEmpty()}};
}

QString Backend::save(const QString &id, const QVariantMap &draft) {
    const auto current = m_store->task(id);
    if (!current)
        return tr("This task is no longer here");
    Task edited = *current;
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

    // The due date moves only as far as it was changed: a date typed over
    // keeps the time of day, and one left alone keeps the very instant
    // another app gave it, seconds and all.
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
    // No reminder switches it off and keeps the offset, so that switching
    // it back on restores it. An offset switches it on.
    if (draft.contains("reminder")) {
        const int reminder = draft.value("reminder").toInt();
        edited.notificationEnabled = reminder >= 0;
        if (reminder >= 0)
            edited.notifyBefore = reminder;
    }
    // A due date or an offset that moved is one to be reminded of again.
    const int fallback = m_store->reminderSettings().defaultReminder;
    if (edited.dueDate != current->dueDate
        || ReminderOffset::effective(edited, fallback) != ReminderOffset::effective(*current, fallback)) {
        edited.notificationSent = false;
        edited.lastNotificationAt = {};
        edited.snoozedUntil = {};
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
    // A subtask typed and never added is added, rather than lost at Save.
    const QString typedSubtask = draft.value("typedSubtask").toString().trimmed();
    if (!typedSubtask.isEmpty() && subtasks.size() < 50)
        subtasks << Subtask{newId(), typedSubtask, false};
    if (subtasks.size() > 50)
        return tr("A task can have 50 subtasks at most");
    for (const Subtask &subtask : subtasks)
        if (subtask.title.size() > 100)
            return tr("A subtask can be 100 characters at most");
    edited.subtasks = subtasks;

    // How long it should take: whole minutes up to a week, or nothing. A
    // draft that says nothing of it leaves it be.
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

    // The blockers as the editor has them. One the task already has that
    // is not among the tasks, archived perhaps, was never shown and stays.
    // A draft that says nothing of them leaves them be.
    QStringList picked;
    for (const QVariant &entry : draft.value("blockers").toList())
        picked << (entry.typeId() == QMetaType::QString ? entry.toString() : entry.toMap().value("id").toString());
    const bool said = draft.contains("blockers");
    QStringList blockers;
    for (const QString &had : current->dependencies)
        if ((!said || !m_store->task(had) || picked.contains(had)) && !blockers.contains(had))
            blockers << had;
    for (const QString &added : picked) {
        if (blockers.contains(added))
            continue;
        const auto blocker = m_store->task(added);
        if (!blocker)
            return tr("A task picked as a blocker is no longer here");
        if (DependencyGraph::wouldCreateCycle(m_store->tasks(), id, added))
            return tr("\"%1\" waits for this task, so this one can't wait for it").arg(blocker->title);
        blockers << added;
    }
    if (blockers.size() > 50)
        return tr("A task can be blocked by 50 others at most");
    edited.dependencies = blockers;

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
        });
    });
}
