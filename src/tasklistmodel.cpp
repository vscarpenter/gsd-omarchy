#include "tasklistmodel.h"

#include "duedate.h"
#include "escalation.h"
#include "timetracking.h"

#include <algorithm>

int TaskListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_tasks.size();
}

QVariant TaskListModel::data(const QModelIndex &index, int role) const {
    if (index.row() < 0 || index.row() >= m_tasks.size())
        return {};
    const Task &task = m_tasks[index.row()];
    switch (role) {
    case TaskIdRole:
        return task.id;
    case TitleRole:
        return task.title;
    case NoteRole:
        return task.description;
    case CompletedRole:
        return task.completed;
    case TagsRole:
        return task.tags;
    case HasDueRole:
        return task.dueDate.isValid();
    case DueDaysRole:
        return task.dueDate.isValid() ? static_cast<int>(m_today.daysTo(DueTime::dateOf(task.dueDate, m_zone))) : 0;
    case DueMinutesRole: {
        const auto time = task.dueDate.isValid() ? DueTime::timeOf(task.dueDate, m_zone) : std::nullopt;
        return time ? time->hour() * 60 + time->minute() : -1;
    }
    case RepeatRole:
        return task.recurrence;
    case SubtasksDoneRole:
        return static_cast<int>(std::count_if(task.subtasks.begin(), task.subtasks.end(),
                                              [](const Subtask &subtask) { return subtask.completed; }));
    case TimeSpentRole:
        return TimeTracking::spent(task);
    case RunningSinceRole:
        // Milliseconds since 1970, or 0 with no timer running.
        if (const auto since = TimeTracking::runningSince(task))
            return static_cast<double>(since->toMSecsSinceEpoch());
        return 0.0;
    case QuadrantRole:
        return static_cast<int>(task.quadrant());
    case BlockedByRole:
        return m_links.blockedBy.value(task.id);
    case BlockingRole:
        return m_links.blocking.value(task.id);
    case SnoozedUntilRole:
        return m_now.isValid() && task.snoozedUntil.isValid() && task.snoozedUntil > m_now && !task.completed
                   ? static_cast<double>(task.snoozedUntil.toMSecsSinceEpoch())
                   : 0.0;
    case SubtaskCountRole:
        return static_cast<int>(task.subtasks.size());
    case EscalatingRole:
        return m_now.isValid() && Escalation::evaluate(task, m_now, m_escalationWindowDays, m_zone).escalating;
    case EscalationTargetRole: {
        if (!m_now.isValid())
            return -1;
        const Escalation::Result res = Escalation::evaluate(task, m_now, m_escalationWindowDays, m_zone);
        return res.target.has_value() ? static_cast<int>(Escalation::targetQuadrant(*res.target)) : -1;
    }
    case TodayRankRole:
        return m_todayRanks.value(task.id, 0);
    }
    return {};
}

QHash<int, QByteArray> TaskListModel::roleNames() const {
    return {{TaskIdRole, "taskId"},
            {TitleRole, "title"},
            {NoteRole, "note"},
            {CompletedRole, "completed"},
            {TagsRole, "tags"},
            {HasDueRole, "hasDue"},
            {DueDaysRole, "dueDays"},
            {DueMinutesRole, "dueMinutes"},
            {RepeatRole, "repeat"},
            {SubtasksDoneRole, "subtasksDone"},
            {SubtaskCountRole, "subtaskCount"},
            {SnoozedUntilRole, "snoozedUntil"},
            {QuadrantRole, "quadrant"},
            {BlockedByRole, "blockedBy"},
            {BlockingRole, "blocking"},
            {TimeSpentRole, "timeSpent"},
            {RunningSinceRole, "runningSince"},
            {EscalatingRole, "escalating"},
            {EscalationTargetRole, "escalationTarget"},
            {TodayRankRole, "todayRank"}};
}

int TaskListModel::activeCount() const {
    int active = 0;
    for (const Task &task : m_tasks)
        active += task.completed ? 0 : 1;
    return active;
}

int TaskListModel::indexOf(const QString &id) const {
    for (qsizetype i = 0; i < m_tasks.size(); ++i)
        if (m_tasks[i].id == id)
            return static_cast<int>(i);
    return -1;
}

void TaskListModel::setTasks(const QList<Task> &tasks, const QDate &today, const QTimeZone &zone,
                             const QDateTime &now, const DependencyGraph::Counts &links,
                             std::optional<int> escalationWindowDays, const QHash<QString, int> &todayRanks) {
    beginResetModel();
    m_tasks = tasks;
    m_links = links;
    m_now = now;
    m_today = today;
    m_zone = zone;
    m_escalationWindowDays = escalationWindowDays;
    m_todayRanks = todayRanks;
    endResetModel();
    emit countsChanged();
}
