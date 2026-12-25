#include "reminders.h"

#include <QLocale>
#include <algorithm>
#include <limits>

#include "duedate.h"

ReminderScheduler::ReminderScheduler(TaskStore *store, Notifier *notifier, QObject *parent, Mode mode)
    : QObject(parent), m_store(store), m_notifier(notifier), m_mode(mode) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ReminderScheduler::check);
    connect(m_store, &TaskStore::changed, this, &ReminderScheduler::check);
    check();
}

void ReminderScheduler::setWakeTimer(WakeTimer *wake) {
    m_wake = wake;
    if (m_wake)
        m_wake->arm(next());
}

void ReminderScheduler::show(const Task &task) {
    m_notifier->show(task.id, task.title, bodyFor(task),
                     {{QStringLiteral("default"), tr("Open")},
                      {QStringLiteral("complete"), tr("Complete")},
                      {QStringLiteral("snooze"), tr("Snooze 1 hour")}});
    m_showing << task.id;
    m_store->markReminderSent(task.id);
    emit reminded(task.id);
}

void ReminderScheduler::showDue(const QDateTime &plannedAt) {
    // Planned as of just before that time, so the reminder the timer was
    // armed for is among them, and so is any other that came due since.
    const QDateTime asOf = plannedAt.addMSecs(-1);
    const QDateTime now = m_store->currentTime();
    const ReminderSettings settings = m_store->reminderSettings();
    QList<Task> due;
    for (const Task &task : m_store->tasks())
        if (const auto fire = ReminderPlanner::fireTime(task, settings, asOf, m_store->timeZone()); fire && *fire <= now)
            due << task;
    for (const Task &task : due)
        show(task);
    check();
}

QDateTime ReminderScheduler::next() const {
    QDateTime soonest;
    for (const QDateTime &fire : m_planned)
        if (!soonest.isValid() || fire < soonest)
            soonest = fire;
    return soonest;
}

void ReminderScheduler::sleeping(bool goingToSleep) {
    if (!goingToSleep)
        check();
}

QString ReminderScheduler::bodyFor(const Task &task) const {
    const QTimeZone zone = m_store->timeZone();
    const QLocale locale;
    const QDate day = DueTime::dateOf(task.dueDate, zone);
    const auto time = DueTime::timeOf(task.dueDate, zone);
    const bool today = day == m_store->today();
    QString due;
    if (time && today)
        due = tr("Due at %1").arg(locale.toString(*time, QLocale::ShortFormat));
    else if (time)
        due = tr("Due %1 at %2").arg(locale.toString(day, QLocale::ShortFormat), locale.toString(*time, QLocale::ShortFormat));
    else if (today)
        due = tr("Due today");
    else
        due = tr("Due %1").arg(locale.toString(day, QLocale::ShortFormat));
    // The note's first line says what the task is about.
    const QString note = task.description.section(QLatin1Char('\n'), 0, 0).trimmed();
    return note.isEmpty() ? due : due + QLatin1Char('\n') + note;
}

void ReminderScheduler::check() {
    // Showing a reminder writes to the store, which asks for another look:
    // that one waits for this one to finish.
    if (m_checking) {
        m_again = true;
        return;
    }
    m_checking = true;
    do {
        m_again = false;
        const QDateTime now = m_store->currentTime();
        const QTimeZone zone = m_store->timeZone();
        const ReminderSettings settings = m_store->reminderSettings();

        // What was planned and has come due is shown, if the task still
        // asks for it at that time: it may have been finished or moved.
        // On demand, that is left to the run the timer starts.
        const QHash<QString, QDateTime> planned = m_planned;
        m_planned.clear();
        for (auto due = planned.cbegin(); m_mode == Timed && due != planned.cend(); ++due) {
            if (due.value() > now)
                continue;
            const auto task = m_store->task(due.key());
            if (task && ReminderPlanner::fireTime(*task, settings, due.value().addMSecs(-1), zone) == due.value())
                show(*task);
        }
        plan(now);
    } while (m_again);
    m_checking = false;
}

void ReminderScheduler::plan(const QDateTime &now) {
    const QTimeZone zone = m_store->timeZone();
    const ReminderSettings settings = m_store->reminderSettings();
    const bool snoozeRanOut = m_snoozeEnds.isValid() && m_snoozeEnds <= now;
    m_snoozeEnds = {};
    QSet<QString> open;
    for (const Task &task : m_store->tasks()) {
        if (!task.completed)
            open << task.id;
        if (const auto fire = ReminderPlanner::fireTime(task, settings, now, zone))
            m_planned.insert(task.id, *fire);
        if (task.snoozedUntil.isValid() && task.snoozedUntil > now
            && (!m_snoozeEnds.isValid() || task.snoozedUntil < m_snoozeEnds))
            m_snoozeEnds = task.snoozedUntil;
    }
    // A reminder for a task that was finished or deleted has no use.
    for (auto showing = m_showing.begin(); showing != m_showing.end();) {
        if (open.contains(*showing)) {
            ++showing;
        } else {
            m_notifier->withdraw(*showing);
            showing = m_showing.erase(showing);
        }
    }
    if (snoozeRanOut)
        emit moved();
    if (m_wake)
        m_wake->arm(next());

    // Asleep until the next thing happens, however far off. A timer holds
    // 24 days at most; waking then only plans again.
    QDateTime wake = next();
    if (m_snoozeEnds.isValid() && (!wake.isValid() || m_snoozeEnds < wake))
        wake = m_snoozeEnds;
    if (wake.isValid() && m_mode == Timed) {
        const qint64 wait = std::clamp<qint64>(now.msecsTo(wake) + 1, 1, std::numeric_limits<int>::max());
        m_timer.start(static_cast<int>(wait));
    } else {
        m_timer.stop();
    }
}
