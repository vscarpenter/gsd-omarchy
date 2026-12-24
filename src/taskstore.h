#pragma once

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>
#include <functional>
#include <optional>

#include "task.h"

// Where the tasks live: one SQLite file, and the only path by which a task
// changes. Every write stamps updatedAt from the store's clock, which is the
// key the other clients compare when sync arrives, so nothing else may set it.
//
// A task id is in exactly one of two places: the active tasks, or the trash.
// Deleting moves the whole record to the trash, where it stays for 30 days.
class TaskStore : public QObject {
    Q_OBJECT

public:
    using Clock = std::function<QDateTime()>;

    // Tests pass ":memory:" and a clock they control.
    explicit TaskStore(const QString &path, Clock clock = {}, QObject *parent = nullptr);
    ~TaskStore() override;

    // False when the file could not be opened or read; error() says why, and
    // every write is then refused rather than lost quietly.
    bool isOpen() const { return m_open; }
    QString error() const { return m_error; }

    const QList<Task> &tasks() const { return m_tasks; }
    std::optional<Task> task(const QString &id) const;
    int trashCount() const { return m_trash.size(); }

    // Each returns the task as stored, or nothing when it was refused: an
    // unknown id, a broken limit (see problem()), or a write that failed.
    std::optional<Task> add(Task task);
    std::optional<Task> update(Task task);
    std::optional<Task> setCompleted(const QString &id, bool completed);
    std::optional<Task> setQuadrant(const QString &id, Quadrant quadrant);

    bool remove(const QString &id);
    // Back from the trash with its timestamps as they were: a faithful undo.
    bool restore(const QString &id);
    // Drops what has been in the trash since before the start of the day 30
    // days ago. Runs on open.
    int purgeTrash();

    // A small setting, kept beside the tasks.
    QString setting(const QString &key, const QString &fallback = {}) const;
    void setSetting(const QString &key, const QString &value);

signals:
    void changed();

private:
    bool run(const QString &sql, const QVariantList &values = {});
    bool migrate();
    bool load();
    bool write(const Task &task);
    QDateTime now() const;
    void fail(const QString &what);

    QString m_connection;
    Clock m_clock;
    bool m_open = false;
    QString m_error;
    QList<Task> m_tasks;
    struct Trashed {
        Task task;
        QDateTime deletedAt;
    };
    QList<Trashed> m_trash;
};
