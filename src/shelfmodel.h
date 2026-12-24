#pragma once

#include <QAbstractListModel>
#include <QDate>
#include <QDateTime>
#include <QTimeZone>

#include "task.h"

// A task that is put away, and when: archived, or deleted.
struct ShelfEntry {
    Task task;
    QDateTime when;
};

// The archive or the trash as a list, most recently put away on top.
class ShelfModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Roles {
        TaskIdRole = Qt::UserRole + 1,
        TitleRole,
        // 0 to 3, in the matrix's order.
        QuadrantRole,
        TagsRole,
        // When it was put away: the local day it happened, as year-month-day.
        DayRole,
        // For the trash: how many days until it is gone for good. It goes at
        // the start of the day 30 days after the one it was deleted on, so
        // zero is its last day.
        DaysLeftRole
    };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_entries.size(); }
    // What the keyboard acts on: the row it is on, by number.
    Q_INVOKABLE QString idAt(int row) const;
    Q_INVOKABLE QString titleAt(int row) const;
    void setEntries(QList<ShelfEntry> entries, const QDate &today, const QTimeZone &zone);

signals:
    void countChanged();

private:
    QList<ShelfEntry> m_entries;
    QDate m_today;
    QTimeZone m_zone{QTimeZone::LocalTime};
};
