#pragma once

#include <QDateTime>
#include <QTimeZone>
#include <optional>

#include "task.h"

// Repeating tasks. Completing one makes the next: a new task that carries
// the repeat forward, while the completed one stays behind as history.
namespace Recurrence {

// The due date after this one: a day, a week or a calendar month on, counted
// on the local calendar so a task due at local midnight stays there across a
// daylight-saving change. A month on from the 31st is the month's last day.
// Invalid for a task that does not repeat.
QDateTime nextDueDate(const QDateTime &prior, const QString &recurrence, const QTimeZone &zone);

// The task that follows a completed repeating one, or nothing when it does
// not repeat. It is a new task: its own id and dates, its subtasks to do
// again, no tracked time, no reminder state and no top-three pick.
std::optional<Task> next(const Task &completed, const QDateTime &now, const QTimeZone &zone);

} // namespace Recurrence
