#pragma once

#include <QDate>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QTimeZone>
#include <cmath>

#include "task.h"

// Honest review metrics computed purely from the current task set (excluding
// Saved items), with no streaks, badges, or gamification.
namespace Analytics {

constexpr int topTagsLimit = 8;
constexpr int upcomingLimit = 5;

struct TrendPoint {
    QDate day;
    int created = 0;
    int completed = 0;
};

struct QuadrantStat {
    Quadrant quadrant = Quadrant::DoFirst;
    int total = 0;
    int completed = 0;

    int active() const { return total - completed; }
    double completionRate() const { return total == 0 ? 0.0 : static_cast<double>(completed) / static_cast<double>(total); }
};

struct TagStat {
    QString tag;
    int count = 0;
    int completed = 0;

    double completionRate() const { return count == 0 ? 0.0 : static_cast<double>(completed) / static_cast<double>(count); }
};

struct DashboardStats {
    int active = 0;
    int completed = 0;
    double completionRate = 0.0;
    int trackedTotalMinutes = 0;
    int estimatedTotalMinutes = 0;
    int overdueCount = 0;
    int dueTodayCount = 0;
    int dueThisWeekCount = 0;
    int noDueDateCount = 0;
    int completedToday = 0;
    int completedThisWeek = 0;
    int currentStreak = 0;
    int longestStreak = 0;
    QList<bool> last7Days;
    QList<TrendPoint> trend;
    QList<QuadrantStat> quadrantStats;
    int activeByQuadrant[4] = {0, 0, 0, 0};
    int minutesByQuadrant[4] = {0, 0, 0, 0};
    QList<TagStat> topTags;
    QList<Task> upcoming;
};

DashboardStats compute(const QList<Task> &stored, int windowDays, const QDateTime &now, const QTimeZone &zone);

// Round half up to an integer percentage (0..100), matching sibling apps.
inline int percentInt(double rate) {
    return static_cast<int>(std::lround(rate * 100.0));
}

} // namespace Analytics
