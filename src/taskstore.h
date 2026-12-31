#pragma once

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimeZone>
#include <QTimer>
#include <functional>
#include <optional>

#include "backup.h"
#include "syncqueue.h"
#include "reminder.h"
#include "task.h"
#include "weeklysweep.h"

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

    // Saved items, task duplication, and Today's top three picks.
    std::optional<Task> moveToSaved(const QString &id);
    std::optional<Task> updateSavedNotes(const QString &id, const QString &notes);
    std::optional<Task> returnToMatrix(const QString &id, Quadrant quadrant, const QDateTime &dueDate);
    std::optional<Task> duplicate(const QString &id, const QString &copyTitle);
    std::optional<Task> setFocus(const QString &id, const std::optional<QString> &focusDate,
                                 const std::optional<int> &focusRank);

    // Per-device escalation window (0 Off, 1, 2, 3, or 7 days) and weekly sweep state.
    int escalationWindow() const;
    void setEscalationWindow(int setting);
    QDateTime lastSweptAt() const;
    void setLastSweptAt(const QDateTime &at);
    WeeklySweep::Reminder sweepReminder() const;
    void setSweepReminder(const WeeklySweep::Reminder &reminder);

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
    // Reads it again only when another run, such as a `gsd` command, wrote
    // to it since the last read, and says which tasks that changed. False
    // when it could not be read: what is held here is then out of date.
    bool catchUp();
    // Catches up by itself whenever the file changes, for as long as the
    // window is open.
    void watchFile();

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

    // --- For the sync with the other GSD apps. ---

    // What waits to be sent, oldest first, and what was given up on.
    QList<QueueItem> pendingQueue() const;
    QList<QueueItem> failedQueue() const;
    // How much waits, without reading what: the changes still to send,
    // those given up on, and when the oldest waiting one was queued.
    struct QueueSummary {
        int pending = 0;
        int failed = 0;
        qint64 oldestPending = 0;
    };
    QueueSummary queueSummary() const;
    void markQueueItemDone(qint64 id);
    void bumpQueueRetry(qint64 id, const QString &error, qint64 attemptAtMs, bool nowFailed);
    // Failed items wait again, each with its five tries back.
    void requeueFailed();
    // Per-item recovery for a failed sync queue row: retry re-enqueues the
    // latest local task (or delete); dismiss clears the failure and moves any
    // unsynced local task to Trash while leaving the cloud copy untouched.
    QString recoverFailedQueueItem(qint64 queueId, bool retry);
    // Queues the task as it is stored, with no new stamp, so that the
    // server's copy still wins when it is the newer one.
    bool enqueueUpdate(const Task &task);
    // Every queued delete goes, as at each sign-in: a delete made while
    // signed out stays on this device. Returns the ids of the plain ones
    // (the trash's, not an archive's), whose server copies come back.
    QStringList dropQueuedDeletes();

    // What a sync run writes for the server. None of these gives the task a
    // new stamp or queues anything, and none says the store changed: the
    // run says so once, with announceRemote().
    bool upsertFromRemote(const Task &task);
    // Leaves the task when a change to it waits to be sent.
    bool deleteFromRemote(const QString &id);
    // A task the server never got and gave up on: into the trash, where it
    // can be had back, with its queue rows gone. Left alone when a change
    // to it waits again.
    bool abandonToTrash(const QString &id, qint64 deletedAtMs);
    // When the id was archived or deleted, or nothing when it was not.
    std::optional<qint64> tombstoneAtMs(const QString &id) const;
    bool removeTombstone(const QString &id);
    std::optional<Task> buriedTask(const QString &id) const;
    bool isArchived(const QString &id) const;
    // Moves the task's stamp, only while it still holds `fromMs`.
    bool restampIfUnchanged(const QString &id, qint64 fromMs, qint64 toMs);
    void announceRemote(const QStringList &ids);

    // Where the last pull got to, and under which contract; this device's
    // id, made the first time it is asked for; the account the data
    // belongs to; and the ids of deletes dropped at a sign-in.
    QString syncCursor() const { return setting(QStringLiteral("sync.cursor")); }
    void setSyncCursor(const QString &cursor) { setSetting(QStringLiteral("sync.cursor"), cursor); }
    QString encryptedSyncCursor() const { return setting(QStringLiteral("e2ee.cursor")); }
    void setEncryptedSyncCursor(const QString &cursor) { setSetting(QStringLiteral("e2ee.cursor"), cursor); }
    QString e2eePinJson() const { return setting(QStringLiteral("e2ee.pin")); }
    void setE2eePinJson(const QString &pinJson) { setSetting(QStringLiteral("e2ee.pin"), pinJson); }
    int pullContractVersion() const { return setting(QStringLiteral("sync.contract")).toInt(); }
    void setPullContractVersion(int version) { setSetting(QStringLiteral("sync.contract"), QString::number(version)); }
    QString deviceId();
    QString syncOwner() const { return setting(QStringLiteral("sync.owner")); }
    void setSyncOwner(const QString &owner) { setSetting(QStringLiteral("sync.owner"), owner); }
    QStringList resurrectOnSight() const;
    void rememberResurrectOnSight(const QStringList &ids);
    void forgetResurrectOnSight(const QStringList &ids);

    // The last 500 runs, newest first, totals across them, and clearing them.
    void insertHistory(const SyncHistoryEntry &entry);
    QList<SyncHistoryEntry> history(int limit = 50) const;
    SyncHistoryStats historyStats() const;
    void clearHistory();

    // Every task, archived and deleted ones too, with the queue and the
    // cursor, in one stroke: for starting afresh under another account.
    bool eraseTasks();
    // Clears the sync queue and pull cursor while keeping local tasks.
    bool clearSyncState();
    // Erases all tasks, archive, trash, custom views, archive settings,
    // sync queue, history and sync account metadata, keeping deviceId and
    // reminder settings.
    bool eraseAllData();

signals:
    void changed();
    // A sync run changed these tasks, so that an undo that would write an
    // older copy of one over it can be forgotten.
    void remoteChanged(const QStringList &ids);
    // All local data and settings were wiped (account deletion).
    void dataErased();

private:
    bool run(const QString &sql, const QVariantList &values = {});
    bool migrate();
    bool load();
    std::optional<qint64> dataVersion() const;
    bool write(const Task &task);
    // Runs the body in one transaction, or inside the one already open.
    bool atomically(const std::function<bool()> &body);
    bool m_inTransaction = false;
    // Queues a change, to be called in the transaction that makes it.
    bool enqueue(const QString &taskId, QueueItem::Op op, const Task *payload, qint64 atMs);
    bool save(const Task &task, QueueItem::Op op);
    QList<QueueItem> queue(bool failed) const;
    bool hasPending(const QString &id) const;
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
    // SQLite's count of what other connections wrote, as of the last read.
    qint64 m_dataVersion = 0;
    QFileSystemWatcher m_watcher;
    QTimer m_settle;
    QString m_error;
    QList<Task> m_tasks;
    QList<ArchivedTask> m_archive;
    QList<DeletedTask> m_trash;
};
