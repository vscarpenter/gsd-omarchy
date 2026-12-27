#include "analytics.h"

#include "timetracking.h"

#include <QHash>
#include <QSet>
#include <algorithm>

namespace Analytics {

namespace {

QDateTime completionInstant(const Task &task) {
    return task.completedAt.isValid() ? task.completedAt : task.updatedAt;
}

} // namespace

DashboardStats compute(const QList<Task> &stored, int windowDays, const QDateTime &now, const QTimeZone &zone) {
    QList<Task> tasks;
    tasks.reserve(stored.size());
    for (const Task &task : stored) {
        if (!task.savedAt.isValid())
            tasks << task;
    }

    DashboardStats out;
    out.last7Days.fill(false, 7);
    const QDate today = now.toTimeZone(zone).date();
    const QDate weekStart = today.addDays(-(today.dayOfWeek() % 7)); // Sunday start, matching web startOfWeek
    const QDate weekEnd = today.addDays(7);

    QList<Task> activeTasks;
    QHash<QString, int> tagTotal;
    QHash<QString, int> tagDone;
    QSet<QDate> completionDays;
    int quadrantTotal[4] = {0, 0, 0, 0};
    int quadrantDone[4] = {0, 0, 0, 0};

    for (const Task &task : tasks) {
        const int q = static_cast<int>(task.quadrant());
        const int spent = TimeTracking::spent(task);
        ++quadrantTotal[q];
        out.trackedTotalMinutes += spent;
        out.minutesByQuadrant[q] += spent;
        if (task.estimatedMinutes.has_value())
            out.estimatedTotalMinutes += *task.estimatedMinutes;

        if (task.completed) {
            ++out.completed;
            ++quadrantDone[q];
            const QDateTime doneAt = completionInstant(task);
            if (doneAt.isValid()) {
                const QDate doneDay = doneAt.toTimeZone(zone).date();
                completionDays.insert(doneDay);
                if (doneDay == today)
                    ++out.completedToday;
                if (doneDay >= weekStart)
                    ++out.completedThisWeek;
            }
        } else {
            ++out.active;
            ++out.activeByQuadrant[q];
            activeTasks << task;
            if (!task.dueDate.isValid()) {
                ++out.noDueDateCount;
            } else {
                const QDate dueLocal = task.dueDate.toTimeZone(zone).date();
                if (dueLocal < today)
                    ++out.overdueCount;
                else if (dueLocal == today)
                    ++out.dueTodayCount;
                if (dueLocal >= today && dueLocal < weekEnd)
                    ++out.dueThisWeekCount;
            }
        }

        for (const QString &tag : task.tags) {
            ++tagTotal[tag];
            if (task.completed)
                ++tagDone[tag];
        }
    }

    if (!completionDays.isEmpty()) {
        QDate check = today;
        while (completionDays.contains(check)) {
            ++out.currentStreak;
            check = check.addDays(-1);
        }
        QList<QDate> sortedDays = completionDays.values();
        std::sort(sortedDays.begin(), sortedDays.end(), std::greater<QDate>());
        int longest = 0;
        int run = 1;
        for (qsizetype i = 1; i < sortedDays.size(); ++i) {
            if (sortedDays[i].daysTo(sortedDays[i - 1]) == 1) {
                ++run;
            } else {
                longest = std::max(longest, run);
                run = 1;
            }
        }
        out.longestStreak = std::max({longest, run, out.currentStreak});
        for (int i = 0; i < 7; ++i)
            out.last7Days[i] = completionDays.contains(today.addDays(-(6 - i)));
    }

    out.completionRate = tasks.isEmpty() ? 0.0 : static_cast<double>(out.completed) / static_cast<double>(tasks.size());

    const Quadrant quadrants[4] = {Quadrant::DoFirst, Quadrant::Schedule, Quadrant::Delegate, Quadrant::Eliminate};
    for (int i = 0; i < 4; ++i)
        out.quadrantStats << QuadrantStat{quadrants[i], quadrantTotal[i], quadrantDone[i]};

    const int days = std::max(0, windowDays);
    out.trend.reserve(days);
    for (int back = days - 1; back >= 0; --back) {
        const QDate day = today.addDays(-back);
        int created = 0;
        int completed = 0;
        for (const Task &task : tasks) {
            if (task.createdAt.isValid() && task.createdAt.toTimeZone(zone).date() == day)
                ++created;
            const QDateTime doneAt = completionInstant(task);
            if (task.completed && doneAt.isValid() && doneAt.toTimeZone(zone).date() == day)
                ++completed;
        }
        out.trend << TrendPoint{day, created, completed};
    }

    QList<TagStat> tags;
    tags.reserve(tagTotal.size());
    for (auto it = tagTotal.constBegin(); it != tagTotal.constEnd(); ++it)
        tags << TagStat{it.key(), it.value(), tagDone.value(it.key(), 0)};
    std::sort(tags.begin(), tags.end(), [](const TagStat &a, const TagStat &b) {
        return a.count != b.count ? a.count > b.count : a.tag < b.tag;
    });
    if (tags.size() > topTagsLimit)
        tags.resize(topTagsLimit);
    out.topTags = std::move(tags);

    QList<Task> datedUpcoming;
    for (const Task &task : activeTasks) {
        if (task.dueDate.isValid() && task.dueDate.toTimeZone(zone).date() >= today)
            datedUpcoming << task;
    }
    std::sort(datedUpcoming.begin(), datedUpcoming.end(), [](const Task &a, const Task &b) {
        const qint64 da = a.dueDate.toMSecsSinceEpoch();
        const qint64 db = b.dueDate.toMSecsSinceEpoch();
        if (da != db)
            return da < db;
        return a.createdAt.toMSecsSinceEpoch() > b.createdAt.toMSecsSinceEpoch();
    });
    if (datedUpcoming.size() > upcomingLimit)
        datedUpcoming.resize(upcomingLimit);
    out.upcoming = std::move(datedUpcoming);

    return out;
}

} // namespace Analytics
