#include "shelfmodel.h"

#include <algorithm>

int ShelfModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_entries.size();
}

QVariant ShelfModel::data(const QModelIndex &index, int role) const {
    if (index.row() < 0 || index.row() >= m_entries.size())
        return {};
    const ShelfEntry &entry = m_entries[index.row()];
    switch (role) {
    case TaskIdRole:
        return entry.task.id;
    case TitleRole:
        return entry.task.title;
    case QuadrantRole:
        return static_cast<int>(entry.task.quadrant());
    case TagsRole:
        return entry.task.tags;
    case DayRole:
        return entry.when.toTimeZone(m_zone).date().toString(Qt::ISODate);
    case DaysLeftRole:
        return static_cast<int>(std::max<qint64>(0, m_today.daysTo(entry.when.toTimeZone(m_zone).date().addDays(30))));
    }
    return {};
}

QHash<int, QByteArray> ShelfModel::roleNames() const {
    return {{TaskIdRole, "taskId"}, {TitleRole, "title"}, {QuadrantRole, "quadrant"},
            {TagsRole, "tags"},     {DayRole, "day"},     {DaysLeftRole, "daysLeft"}};
}

QString ShelfModel::idAt(int row) const {
    return row >= 0 && row < m_entries.size() ? m_entries[row].task.id : QString();
}

QString ShelfModel::titleAt(int row) const {
    return row >= 0 && row < m_entries.size() ? m_entries[row].task.title : QString();
}

void ShelfModel::setEntries(QList<ShelfEntry> entries, const QDate &today, const QTimeZone &zone) {
    std::sort(entries.begin(), entries.end(), [](const ShelfEntry &a, const ShelfEntry &b) {
        return a.when != b.when ? a.when > b.when : a.task.id < b.task.id;
    });
    beginResetModel();
    m_entries = std::move(entries);
    m_today = today;
    m_zone = zone;
    endResetModel();
    emit countChanged();
}
