#pragma once

#include <QAbstractListModel>
#include <QList>

#include "task.h"

// One quadrant's tasks, in the order the pane shows them.
class TaskListModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countsChanged)
    // What the pane's header counts: the tasks still to do.
    Q_PROPERTY(int activeCount READ activeCount NOTIFY countsChanged)

public:
    enum Roles { TaskIdRole = Qt::UserRole + 1, TitleRole, NoteRole, CompletedRole, TagsRole };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_tasks.size(); }
    int activeCount() const;
    const QList<Task> &tasks() const { return m_tasks; }
    // The row of a task, or -1; the pane scrolls its list to the selection.
    Q_INVOKABLE int indexOf(const QString &id) const;
    void setTasks(const QList<Task> &tasks);

signals:
    void countsChanged();

private:
    QList<Task> m_tasks;
};
