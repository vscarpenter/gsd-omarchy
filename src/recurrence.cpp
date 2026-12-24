#include "recurrence.h"

#include "duedate.h"

namespace Recurrence {

QDateTime nextDueDate(const QDateTime &prior, const QString &recurrence, const QTimeZone &zone) {
    if (!prior.isValid())
        return {};
    const QDateTime local = prior.toTimeZone(zone);
    QDate date;
    if (recurrence == QLatin1String("daily"))
        date = local.date().addDays(1);
    else if (recurrence == QLatin1String("weekly"))
        date = local.date().addDays(7);
    else if (recurrence == QLatin1String("monthly"))
        date = local.date().addMonths(1);
    else
        return {};
    return DueTime::at(date, local.time(), zone);
}

std::optional<Task> next(const Task &completed, const QDateTime &now, const QTimeZone &zone) {
    if (completed.recurrence == QLatin1String("none"))
        return std::nullopt;
    Task next = completed;
    next.id = newId();
    next.completed = false;
    next.completedAt = {};
    next.createdAt = next.updatedAt = now;
    next.dueDate = nextDueDate(completed.dueDate, completed.recurrence, zone);
    // One level of lineage: every instance points at the first task.
    next.parentTaskId = completed.parentTaskId ? completed.parentTaskId : std::optional<QString>(completed.id);
    for (Subtask &subtask : next.subtasks)
        subtask.completed = false;
    next.timeEntries.clear();
    next.notificationSent = false;
    next.lastNotificationAt = {};
    next.snoozedUntil = {};
    next.focusDate.reset();
    next.focusRank.reset();
    return next;
}

} // namespace Recurrence
