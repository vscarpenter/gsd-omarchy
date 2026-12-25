#include "dependencies.h"

#include <QQueue>
#include <QSet>

namespace DependencyGraph {

bool wouldCreateCycle(const QList<Task> &tasks, const QString &taskId, const QString &candidateId) {
    if (taskId == candidateId)
        return true;
    QHash<QString, const Task *> byId;
    for (const Task &task : tasks)
        byId.insert(task.id, &task);
    // Breadth first from the candidate, along what each task waits for.
    QQueue<QString> queue;
    queue.enqueue(candidateId);
    QSet<QString> visited;
    while (!queue.isEmpty()) {
        const QString current = queue.dequeue();
        if (current == taskId)
            return true;
        if (visited.contains(current))
            continue;
        visited.insert(current);
        if (const Task *task = byId.value(current))
            for (const QString &dependency : task->dependencies)
                queue.enqueue(dependency);
    }
    return false;
}

QList<Task> uncompletedBlockers(const QList<Task> &tasks, const Task &task) {
    QList<Task> blockers;
    for (const QString &id : task.dependencies)
        for (const Task &other : tasks)
            if (other.id == id) {
                if (!other.completed)
                    blockers << other;
                break;
            }
    return blockers;
}

QList<Task> blocking(const QList<Task> &tasks, const Task &task) {
    QList<Task> waiting;
    for (const Task &other : tasks)
        if (other.dependencies.contains(task.id))
            waiting << other;
    return waiting;
}

Counts counts(const QList<Task> &tasks) {
    QHash<QString, bool> completed;
    for (const Task &task : tasks)
        completed.insert(task.id, task.completed);
    Counts result;
    for (const Task &task : tasks) {
        // An id listed twice is still one task.
        const QSet<QString> blockers(task.dependencies.cbegin(), task.dependencies.cend());
        for (const QString &id : blockers) {
            const auto blocker = completed.constFind(id);
            if (blocker == completed.constEnd())
                continue;
            ++result.blocking[id];
            if (!blocker.value())
                ++result.blockedBy[task.id];
        }
    }
    return result;
}

} // namespace DependencyGraph
