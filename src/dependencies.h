#pragma once

#include "task.h"

#include <QHash>
#include <QList>
#include <QString>

// Which task waits for which. A task lists the ids of the tasks that must
// be completed first; the rules are the ones every GSD app goes by.
namespace DependencyGraph {

// Whether making `candidateId` a blocker of `taskId` would close a circle:
// it would when the task is the candidate itself, or when the candidate
// already waits for the task, directly or through others.
bool wouldCreateCycle(const QList<Task> &tasks, const QString &taskId, const QString &candidateId);

// The tasks this one still waits for. A blocker that is completed, or that
// is no longer among the tasks, holds nothing up.
QList<Task> uncompletedBlockers(const QList<Task> &tasks, const Task &task);

// The tasks that list this one as a blocker.
QList<Task> blocking(const QList<Task> &tasks, const Task &task);

// For every task that has any: how many it still waits for, and how many
// wait for it.
struct Counts {
    QHash<QString, int> blockedBy;
    QHash<QString, int> blocking;
};
Counts counts(const QList<Task> &tasks);

} // namespace DependencyGraph
