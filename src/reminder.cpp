#include "reminder.h"

#include <algorithm>

#include "duedate.h"

void ReminderSettings::setQuietHours(const QString &start, const QString &end) {
    const QTime from = QTime::fromString(start, QStringLiteral("HH:mm"));
    const QTime until = QTime::fromString(end, QStringLiteral("HH:mm"));
    const bool both = from.isValid() && until.isValid();
    quietStart = both ? from : QTime();
    quietEnd = both ? until : QTime();
}

int ReminderOffset::effective(const Task &task, int defaultReminder) {
    return task.notifyBefore.value_or(defaultReminder);
}

const QList<int> &ReminderOptions::presets() {
    static const QList<int> offsets{0, 5, 15, 30, 60, 120, 1440};
    return offsets;
}

QList<int> ReminderOptions::including(std::optional<int> stored) {
    QList<int> offsets = presets();
    if (stored && !offsets.contains(*stored)) {
        offsets << *stored;
        std::sort(offsets.begin(), offsets.end());
    }
    return offsets;
}

ReminderLabel ReminderLabel::of(int minutes) {
    if (minutes == 0)
        return {AtTime, 0};
    if (minutes < 60 || minutes % 60 != 0)
        return {Minutes, minutes};
    if (minutes < 1440 || minutes % 1440 != 0)
        return {Hours, minutes / 60};
    return {Days, minutes / 1440};
}

namespace {

QDateTime baseFireTime(const QDateTime &due, int offsetMinutes, const QTimeZone &zone) {
    if (DueTime::timeOf(due, zone))
        return due.addSecs(-qint64(offsetMinutes) * 60);
    // An all-day task has no time to count back from: counted from
    // midnight, fifteen minutes before would be 23:45 the night before.
    const QDate day = DueTime::dateOf(due, zone).addDays(-(offsetMinutes / 1440));
    return DueTime::at(day, QTime(ReminderPlanner::allDayHour, 0), zone);
}

QDateTime pastQuietHours(const QDateTime &fire, const ReminderSettings &settings, const QTimeZone &zone) {
    if (!settings.quietStart.isValid() || !settings.quietEnd.isValid())
        return fire;
    const QDateTime local = fire.toTimeZone(zone);
    const QTime time = local.time();
    // The window takes its start and not its end, and may run over midnight.
    const bool inWindow = settings.quietEnd < settings.quietStart
                              ? time >= settings.quietStart || time < settings.quietEnd
                              : time >= settings.quietStart && time < settings.quietEnd;
    if (!inWindow)
        return fire;
    const QDateTime endToday = DueTime::at(local.date(), settings.quietEnd, zone);
    return endToday > fire ? endToday : DueTime::at(local.date().addDays(1), settings.quietEnd, zone);
}

} // namespace

std::optional<QDateTime> ReminderPlanner::fireTime(const Task &task, const ReminderSettings &settings,
                                                   const QDateTime &now, const QTimeZone &zone) {
    if (!settings.enabled || !task.notificationEnabled)
        return std::nullopt;
    if (task.completed || task.savedAt.isValid() || !task.dueDate.isValid())
        return std::nullopt;

    const bool snoozed = task.snoozedUntil.isValid() && task.snoozedUntil > now;
    // A running snooze asks for another reminder, even after the first.
    if (task.notificationSent && !snoozed)
        return std::nullopt;
    const QDateTime planned = baseFireTime(task.dueDate, ReminderOffset::effective(task, settings.defaultReminder), zone);
    // A snooze that ends before the reminder's own time changes nothing.
    const QDateTime base = snoozed && task.snoozedUntil >= planned ? task.snoozedUntil : planned;
    if (base <= now)
        return std::nullopt;
    return pastQuietHours(base, settings, zone).toUTC();
}

const QList<int> &Snooze::presets() {
    static const QList<int> minutes{15, 30, 60, 180, 1440, 10080};
    return minutes;
}
