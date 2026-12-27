#include "shelfmodel.h"

#include "captureparser.h"
#include "duedate.h"

#include <algorithm>

int ShelfModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_filtered.size();
}

QVariant ShelfModel::data(const QModelIndex &index, int role) const {
    if (index.row() < 0 || index.row() >= m_filtered.size())
        return {};
    const ShelfEntry &entry = m_filtered[index.row()];
    switch (role) {
    case TaskIdRole:
        return entry.task.id;
    case TitleRole:
        return entry.task.title;
    case NoteRole:
        return entry.task.description;
    case LinksRole:
        return CaptureParser::parse(entry.task.description).urls;
    case QuadrantRole:
        return static_cast<int>(entry.task.quadrant());
    case TagsRole:
        return entry.task.tags;
    case DayRole:
        return entry.when.toTimeZone(m_zone).date().toString(Qt::ISODate);
    case DaysLeftRole:
        return static_cast<int>(std::max<qint64>(0, m_today.daysTo(entry.when.toTimeZone(m_zone).date().addDays(30))));
    case DueDateRole:
        return entry.task.dueDate.isValid() ? DueTime::dateOf(entry.task.dueDate, m_zone).toString(Qt::ISODate)
                                            : QString();
    case DueTimeRole:
        if (entry.task.dueDate.isValid())
            if (const auto t = DueTime::timeOf(entry.task.dueDate, m_zone))
                return t->toString(QStringLiteral("HH:mm"));
        return QString();
    }
    return {};
}

QHash<int, QByteArray> ShelfModel::roleNames() const {
    return {{TaskIdRole, "taskId"},     {TitleRole, "title"},       {NoteRole, "note"},
            {LinksRole, "links"},       {QuadrantRole, "quadrant"}, {TagsRole, "tags"},
            {DayRole, "day"},           {DaysLeftRole, "daysLeft"}, {DueDateRole, "dueDate"},
            {DueTimeRole, "dueTime"}};
}

void ShelfModel::setFilter(const QString &query) {
    if (m_filter == query)
        return;
    m_filter = query;
    emit filterChanged();
    applyFilter();
}

QString ShelfModel::idAt(int row) const {
    return row >= 0 && row < m_filtered.size() ? m_filtered[row].task.id : QString();
}

QString ShelfModel::titleAt(int row) const {
    return row >= 0 && row < m_filtered.size() ? m_filtered[row].task.title : QString();
}

QString ShelfModel::noteAt(int row) const {
    return row >= 0 && row < m_filtered.size() ? m_filtered[row].task.description : QString();
}

int ShelfModel::quadrantAt(int row) const {
    return row >= 0 && row < m_filtered.size() ? static_cast<int>(m_filtered[row].task.quadrant()) : 0;
}

QString ShelfModel::dueDateAt(int row) const {
    if (row < 0 || row >= m_filtered.size() || !m_filtered[row].task.dueDate.isValid())
        return {};
    return DueTime::dateOf(m_filtered[row].task.dueDate, m_zone).toString(Qt::ISODate);
}

QString ShelfModel::dueTimeAt(int row) const {
    if (row < 0 || row >= m_filtered.size() || !m_filtered[row].task.dueDate.isValid())
        return {};
    if (const auto t = DueTime::timeOf(m_filtered[row].task.dueDate, m_zone))
        return t->toString(QStringLiteral("HH:mm"));
    return {};
}

int ShelfModel::indexOf(const QString &id) const {
    for (qsizetype i = 0; i < m_filtered.size(); ++i)
        if (m_filtered[i].task.id == id)
            return static_cast<int>(i);
    return -1;
}

void ShelfModel::setEntries(QList<ShelfEntry> entries, const QDate &today, const QTimeZone &zone) {
    std::sort(entries.begin(), entries.end(), [](const ShelfEntry &a, const ShelfEntry &b) {
        return a.when != b.when ? a.when > b.when : a.task.id < b.task.id;
    });
    m_all = std::move(entries);
    m_today = today;
    m_zone = zone;
    applyFilter();
}

void ShelfModel::applyFilter() {
    const QString needle = m_filter.trimmed().toLower();
    QList<ShelfEntry> next;
    if (needle.isEmpty()) {
        next = m_all;
    } else {
        for (const ShelfEntry &entry : m_all) {
            bool match = entry.task.title.toLower().contains(needle)
                         || entry.task.description.toLower().contains(needle);
            for (qsizetype i = 0; !match && i < entry.task.tags.size(); ++i)
                match = entry.task.tags[i].toLower().contains(needle);
            if (match)
                next << entry;
        }
    }
    beginResetModel();
    m_filtered = std::move(next);
    endResetModel();
    emit countChanged();
}
