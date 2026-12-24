#include "tasklistmodel.h"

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
    }
    return {};
}

QHash<int, QByteArray> TaskListModel::roleNames() const {
    return {{TaskIdRole, "taskId"}, {TitleRole, "title"}, {NoteRole, "note"}, {CompletedRole, "completed"},
            {TagsRole, "tags"}};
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

void TaskListModel::setTasks(const QList<Task> &tasks) {
    beginResetModel();
    m_tasks = tasks;
    endResetModel();
    emit countsChanged();
}
