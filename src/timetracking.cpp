#include "timetracking.h"

namespace TimeTracking {

std::optional<QDateTime> runningSince(const Task &task) {
    for (const TimeEntry &entry : task.timeEntries)
        if (!entry.endedAt.isValid())
            return entry.startedAt;
    return std::nullopt;
}

std::optional<Task> start(const Task &task, const QDateTime &now) {
    if (runningSince(task))
        return std::nullopt;
    Task started = task;
    TimeEntry entry;
    entry.id = newId(8);
    entry.startedAt = now.toUTC();
    started.timeEntries << entry;
    return started;
}

std::optional<Task> stop(const Task &task, const QDateTime &now) {
    Task stopped = task;
    for (TimeEntry &entry : stopped.timeEntries) {
        if (entry.endedAt.isValid())
            continue;
        // A clock set back meanwhile must not leave an entry that ends
        // before it starts.
        entry.endedAt = std::max(now.toUTC(), entry.startedAt);
        return stopped;
    }
    return std::nullopt;
}

int spent(const Task &task) {
    qint64 minutes = 0;
    for (const TimeEntry &entry : task.timeEntries)
        if (entry.endedAt.isValid())
            minutes += std::max<qint64>(0, entry.startedAt.msecsTo(entry.endedAt) / 60000);
    return static_cast<int>(std::min<qint64>(minutes, std::numeric_limits<int>::max()));
}

Length split(int totalMinutes) {
    if (totalMinutes < 1)
        return {};
    return {totalMinutes / 60, totalMinutes % 60};
}

} // namespace TimeTracking
