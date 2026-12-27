#include "escalation.h"

namespace Escalation {

int normalizeWindowSetting(int setting) {
    switch (setting) {
    case 0:
    case 1:
    case 2:
    case 3:
    case 7:
        return setting;
    default:
        return defaultWindowSetting;
    }
}

std::optional<int> windowDaysForSetting(int setting) {
    const int normalized = normalizeWindowSetting(setting);
    if (normalized == 0)
        return std::nullopt;
    return normalized;
}

QString reasonId(Reason reason) {
    return reason == Reason::Overdue ? QStringLiteral("overdue") : QStringLiteral("due-soon");
}

QString targetId(Target target) {
    return target == Target::UrgentImportant ? QStringLiteral("urgent-important")
                                             : QStringLiteral("urgent-not-important");
}

Quadrant targetQuadrant(Target target) {
    return target == Target::UrgentImportant ? Quadrant::DoFirst : Quadrant::Delegate;
}

Result evaluate(const Task &task, const QDateTime &now, std::optional<int> windowDays, const QTimeZone &zone) {
    if (!task.dueDate.isValid())
        return {};
    const QDate todayLocal = now.toTimeZone(zone).date();
    const QDate dueLocal = task.dueDate.toTimeZone(zone).date();
    const int days = static_cast<int>(todayLocal.daysTo(dueLocal));
    const bool eligible = !task.completed && !task.savedAt.isValid() && !task.urgent;
    if (!eligible || !windowDays.has_value() || days > *windowDays)
        return {false, days, std::nullopt, std::nullopt};
    return {true, days, days < 0 ? Reason::Overdue : Reason::DueSoon,
            task.important ? Target::UrgentImportant : Target::UrgentNotImportant};
}

std::optional<Target> editorTarget(Quadrant quadrant, const QDateTime &dueDate, bool completed, bool saved,
                                   const QDateTime &now, std::optional<int> windowDays, const QTimeZone &zone) {
    Task draft;
    draft.id = QStringLiteral("draft");
    draft.title = QStringLiteral("draft");
    draft.urgent = quadrantUrgent(quadrant);
    draft.important = quadrantImportant(quadrant);
    draft.completed = completed;
    draft.dueDate = dueDate;
    if (saved)
        draft.savedAt = QDateTime::fromMSecsSinceEpoch(0, QTimeZone::UTC);
    return evaluate(draft, now, windowDays, zone).target;
}

} // namespace Escalation
