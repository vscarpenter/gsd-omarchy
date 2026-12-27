#pragma once

#include <QAbstractListModel>
#include <QDate>
#include <QDateTime>
#include <QString>
#include <QTimeZone>

#include "task.h"

// A task that is put away, and when: saved for later, archived, or deleted.
struct ShelfEntry {
    Task task;
    QDateTime when;
};

// Saved, the archive, or the trash as a list, most recently put away on top,
// optionally filtered by a search query over title, note, and tags.
class ShelfModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int totalCount READ totalCount NOTIFY countChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)

public:
    enum Roles {
        TaskIdRole = Qt::UserRole + 1,
        TitleRole,
        NoteRole,
        LinksRole,
        // 0 to 3, in the matrix's order.
        QuadrantRole,
        TagsRole,
        // When it was put away: the local day it happened, as year-month-day.
        DayRole,
        // For the trash: how many days until it is gone for good. It goes at
        // the start of the day 30 days after the one it was deleted on, so
        // zero is its last day.
        DaysLeftRole,
        // Optional due date and time as YYYY-MM-DD and HH:mm, for Saved's Return sheet.
        DueDateRole,
        DueTimeRole
    };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_filtered.size(); }
    int totalCount() const { return m_all.size(); }
    QString filter() const { return m_filter; }
    void setFilter(const QString &query);

    // What the keyboard acts on: the row it is on, by number, or finding an id.
    Q_INVOKABLE QString idAt(int row) const;
    Q_INVOKABLE QString titleAt(int row) const;
    Q_INVOKABLE QString noteAt(int row) const;
    Q_INVOKABLE int quadrantAt(int row) const;
    Q_INVOKABLE QString dueDateAt(int row) const;
    Q_INVOKABLE QString dueTimeAt(int row) const;
    Q_INVOKABLE int indexOf(const QString &id) const;

    void setEntries(QList<ShelfEntry> entries, const QDate &today, const QTimeZone &zone);

signals:
    void countChanged();
    void filterChanged();

private:
    void applyFilter();

    QList<ShelfEntry> m_all;
    QList<ShelfEntry> m_filtered;
    QString m_filter;
    QDate m_today;
    QTimeZone m_zone{QTimeZone::LocalTime};
};
