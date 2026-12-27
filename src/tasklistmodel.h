#pragma once

#include <QAbstractListModel>
#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QList>
#include <QTimeZone>
#include <optional>

#include "dependencies.h"
#include "task.h"

// One quadrant's tasks, in the order the pane shows them.
class TaskListModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countsChanged)
    // What the pane's header counts: the tasks still to do.
    Q_PROPERTY(int activeCount READ activeCount NOTIFY countsChanged)

public:
    enum Roles {
        TaskIdRole = Qt::UserRole + 1,
        TitleRole,
        NoteRole,
        CompletedRole,
        TagsRole,
        // Whether there is a due date; how many local days from today it
        // falls, negative once it has passed; and its time as minutes into
        // the day, or -1 when it is all day. The pane words them, so they
        // follow the language.
        HasDueRole,
        DueDaysRole,
        DueMinutesRole,
        // "none", "daily", "weekly" or "monthly".
        RepeatRole,
        SubtasksDoneRole,
        SubtaskCountRole,
        // When the task's snooze ends, in milliseconds since 1970, or 0
        // when it is not snoozed.
        SnoozedUntilRole,
        // 0 to 3, for a list that mixes the quadrants.
        QuadrantRole,
        BlockedByRole,
        BlockingRole,
        TimeSpentRole,
        RunningSinceRole,
        // Due-soon escalation state and target quadrant (0 DoFirst, 2 Delegate, -1 none).
        EscalatingRole,
        EscalationTargetRole,
        // 1..3 when picked for today's top three, or 0 otherwise.
        TodayRankRole
    };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_tasks.size(); }
    int activeCount() const;
    const QList<Task> &tasks() const { return m_tasks; }
    // The row of a task, or -1; the pane scrolls its list to the selection.
    Q_INVOKABLE int indexOf(const QString &id) const;
    // The day and zone the due dates are counted against.
    // `links` counts, over every task and not only the ones listed here,
    // how many each still waits for and how many wait for it.
    void setTasks(const QList<Task> &tasks, const QDate &today, const QTimeZone &zone, const QDateTime &now = {},
                  const DependencyGraph::Counts &links = {}, std::optional<int> escalationWindowDays = std::nullopt,
                  const QHash<QString, int> &todayRanks = {});

signals:
    void countsChanged();

private:
    QList<Task> m_tasks;
    QDate m_today;
    QDateTime m_now;
    DependencyGraph::Counts m_links;
    QTimeZone m_zone{QTimeZone::LocalTime};
    std::optional<int> m_escalationWindowDays;
    QHash<QString, int> m_todayRanks;
};
