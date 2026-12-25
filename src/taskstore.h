#pragma once

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimeZone>
#include <functional>
#include <optional>

#include "backup.h"
#include "reminder.h"
#include "task.h"

// Where the tasks live: one SQLite file, and the only path by which a task
// changes. Every write stamps updatedAt from the store's clock, which is the
// key the other clients compare when sync arrives, so nothing else may set it.
//
// A task id is in exactly one of three places: the active tasks, the archive,
// or the trash. Deleting moves the whole record to the trash, where it stays
// for 30 days. Nothing here archives a task yet, but an imported archive is
// kept and written back out, so a backup loses nothing by passing through.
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
    // Completing a task that repeats also adds the one that follows it, in
    // the same write, and hands it back as next. Asking for the state the
    // task already has writes nothing: only the change from open to done
    // makes a next one.
    std::optional<Task> setCompleted(const QString &id, bool completed, std::optional<Task> *next = nullptr);
    std::optional<Task> setQuadrant(const QString &id, Quadrant quadrant);

    // To the trash. A task that waited for it stops waiting, in the same
    // stroke.
    bool remove(const QString &id);
    // Back from the trash with its timestamps as they were: a faithful undo.
    bool restore(const QString &id);
    // Drops what has been in the trash since before the start of the day 30
    // days ago. Runs on open, and again when the day turns over.
    int purgeTrash();

    // An id is in exactly one of three places: the tasks, the archive (what
    // is finished and put away) or the trash (what was deleted, for 30 days).
    const QList<ArchivedTask> &archived() const { return m_archive; }
    const QList<DeletedTask> &trashed() const { return m_trash; }
    // Puts completed tasks away, all together or not at all. One that is
    // still to do is passed over. Returns the ids that went.
    QStringList archive(const QStringList &ids);
    // The custom smart views, and the ids of the views that are pinned, in
    // their order. A view is put by its id, new or changed, a hundred at
    // most; one that is removed is unpinned too. Five views are pinned at
    // most.
    const QList<SmartView> &customViews() const { return m_views; }
    bool putView(const SmartView &view);
    bool removeView(const QString &id);
    const QStringList &pinnedViews() const { return m_pinned; }
    void setPinnedViews(const QStringList &ids);

    // Archiving by itself: the setting, and the tasks it says are due to
    // go now, which is none while it is off. A task goes once it has been
    // completed for the days set; one that is saved for later stays.
    const ArchiveSettings &archiveSettings() const { return m_archiving; }
    void setArchiveSettings(const ArchiveSettings &settings);
    QStringList dueForArchive() const;
    // Back among the tasks, as it was when it was put away.
    bool unarchive(const QString &id);
    // Gone for good: there is no bringing these back.
    bool deleteArchived(const QString &id);
    bool deleteTrashed(const QString &id);
    int emptyTrash();

    // The time every write is stamped with: the clock's, to the millisecond.
    QDateTime currentTime() const;
    // The zone the calendar is read in: which day is today, when a day
    // starts, what a month on from a date is. The desktop's own, and it
    // follows a change to it; a test sets one so it reads the same anywhere.
    QTimeZone timeZone() const { return m_zone; }
    void setTimeZone(const QTimeZone &zone) { m_zone = zone; }
    QDate today() const { return currentTime().toTimeZone(m_zone).date(); }

    StoreContents contents() const { return {m_tasks, m_archive, m_trash}; }
    // What an export writes. The archive is left out while it is empty: this
    // app has none of its own yet, and an empty list would tell another
    // client's Replace to clear its archive.
    Backup backup() const;
    // Merges the file in, or replaces everything with it, in one step that
    // either lands whole or changes nothing. The plan says what it did;
    // nothing is written when it is refused, and applied is false when the
    // write failed.
    ImportPlan importBackup(const BackupImport &file, bool replace, bool *applied = nullptr);

    // Reads everything from the file again, for what another run of the
    // app wrote there meanwhile.
    bool reload();

    // How this device reminds. A task added or changed with no offset of
    // its own is written with the default from here.
    const ReminderSettings &reminderSettings() const { return m_reminders; }
    void setReminderSettings(const ReminderSettings &settings);
    // Records that a task's reminder was shown. This is this device's own
    // bookkeeping, so it is the one write that leaves updatedAt alone.
    bool markReminderSent(const QString &id);
    // Holds a task's reminders until then, a year at most. An invalid time
    // ends the snooze.
    std::optional<Task> snooze(const QString &id, const QDateTime &until);
    // Starts the task's timer, or stops it. Starting is refused for a
    // task that is completed, saved for later, or timed already; stopping
    // for one with no timer running. Completing a task stops its timer.
    std::optional<Task> startTimer(const QString &id);
    std::optional<Task> stopTimer(const QString &id);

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
    bool replaceContents(const StoreContents &next);
    void fail(const QString &what);

    QString m_connection;
    Clock m_clock;
    ReminderSettings m_reminders;
    void loadReminderSettings();
    ArchiveSettings m_archiving;
    void loadArchiveSettings();
    QList<SmartView> m_views;
    QStringList m_pinned;
    void loadViews();
    void storeViews();
    QTimeZone m_zone{QTimeZone::LocalTime};
    bool m_open = false;
    QString m_error;
    QList<Task> m_tasks;
    QList<ArchivedTask> m_archive;
    QList<DeletedTask> m_trash;
};
