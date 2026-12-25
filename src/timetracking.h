#pragma once

#include "task.h"

#include <QDateTime>
#include <optional>

// Time spent on a task, kept as entries with a start and an end. The timer
// is data, not a process: a running entry is one with no end yet, and it
// goes on running with the app closed. The rules are the ones every GSD
// app goes by.
namespace TimeTracking {

// When the task's timer was started, or nothing while none runs.
std::optional<QDateTime> runningSince(const Task &task);

// A new running entry. Nothing when one runs already: a task has one
// timer.
std::optional<Task> start(const Task &task, const QDateTime &now);

// The running entry, ended. Nothing when none runs.
std::optional<Task> stop(const Task &task, const QDateTime &now);

// The whole minutes tracked: each ended entry rounded down, then summed.
// A running entry counts for nothing until it is stopped.
int spent(const Task &task);

// How a number of minutes is split for saying: hours, and the minutes
// left over. Under a minute both are 0.
struct Length {
    int hours = 0;
    int minutes = 0;
};
Length split(int totalMinutes);

} // namespace TimeTracking
