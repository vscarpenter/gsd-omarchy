#pragma once

#include <QDateTime>
#include <QString>
#include <QTimeZone>
#include <optional>

#include "task.h"

// Escalation by due date: flags an active, non-saved, non-urgent task whose
// due date has arrived within the configured local-day window (or passed),
// without mutating the task. Pinned by tests/fixtures/cross-platform/escalation-corpus.json.
namespace Escalation {

enum class Reason { Overdue, DueSoon };
enum class Target { UrgentImportant, UrgentNotImportant };

struct Result {
    bool escalating = false;
    std::optional<int> daysUntilDue;
    std::optional<Reason> reason;
    std::optional<Target> target;
};

constexpr int defaultWindowSetting = 2;

// Permitted per-device settings: 0 (Off), 1, 2 (default), 3, or 7 days.
int normalizeWindowSetting(int setting);
std::optional<int> windowDaysForSetting(int setting);

QString reasonId(Reason reason);
QString targetId(Target target);
Quadrant targetQuadrant(Target target);

Result evaluate(const Task &task, const QDateTime &now, std::optional<int> windowDays, const QTimeZone &zone);

// Where an unsaved editor draft would move if it is currently escalating.
std::optional<Target> editorTarget(Quadrant quadrant, const QDateTime &dueDate, bool completed, bool saved,
                                   const QDateTime &now, std::optional<int> windowDays, const QTimeZone &zone);

} // namespace Escalation
