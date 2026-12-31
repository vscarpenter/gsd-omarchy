#pragma once

#include "e2eevault.h"
#include "syncports.h"
#include "syncqueue.h"
#include "task.h"

#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <optional>

struct SyncResult {
    QString status; // "success", "partial" or "error"
    int pushed = 0;
    int pulled = 0;
    int conflicts = 0;
    int failedItems = 0;
    QString error;
    // The run did nothing because no one was signed in, or the server
    // refused the session for good.
    bool notSignedIn = false;
    // The server refused the token itself, which ends the session.
    bool sessionRefused = false;
    // The server could not be reached.
    bool offline = false;
    // E2EE paused this sync run (locked, migrating, rotating, or security alarm).
    bool paused = false;
    QString e2eeState;
    // Pulled, pushed and reconciled with no error, though some pushes may
    // still be failing. What must see data as fresh as the server's, such
    // as archiving by itself, waits for a clean run. Never true when E2EE paused sync.
    bool clean() const { return error.isEmpty() && !paused; }
};

// One run of the sync: pull, push, then reconcile deletions, by the rules
// every GSD app shares. Last write wins, by each task's own stamp.
class SyncEngine {
public:
    // The contract of the fields a pull reads. A cursor written under an
    // older one pulls everything once more.
    static constexpr int pullContractVersion = 4;

    SyncEngine(SyncRemote &remote, StoreGate gate, std::function<QDateTime()> clock,
               std::function<QString()> ownerId, int throttleMs = 100, E2eeSyncContext *e2ee = nullptr);

    SyncResult run(bool triggeredByUser);

    // Every page of a listing, failing closed on cap, page mismatch,
    // mid-listing drift or duplicate task ids.
    static QList<QJsonObject> listAll(SyncRemote &remote, const QString &cursor,
                                      const std::function<void(const TaskListPage &)> &onPage = {},
                                      bool encrypted = false);

private:
    struct ActiveE2ee {
        QByteArray dek;
        int keyVersion = 1;
    };
    struct RemoteEntry {
        QString recordId;
        QString version;
        QDateTime stamp;
        QString deviceId;
    };
    struct PullOutcome {
        int pulled = 0;
        int conflicts = 0;
        bool stampsContract = false;
    };

    template <typename F> auto store(F &&work) {
        decltype(work(std::declval<TaskStore &>())) result{};
        m_gate([&](TaskStore &s) { result = work(s); });
        return result;
    }
    void write(const std::function<void(TaskStore &)> &work) { m_gate(work); }

    void finish(SyncResult &result, const QDateTime &startedAt, int pushFailures, bool triggeredByUser);
    void fence(const QString &owner);
    QList<QJsonObject> listAll(const QString &cursor, const std::function<void(const TaskListPage &)> &onPage = {},
                               bool encrypted = false);
    QHash<QString, RemoteEntry> fetchRemoteIndex(const ActiveE2ee *activeE2ee);
    bool resolveTombstone(const QString &id, const QDateTime &remoteUpdatedAt, const QDateTime &now);
    bool hasQueued(const QString &taskId, bool deletes);
    PullOutcome pull(const QString &owner, const ActiveE2ee *activeE2ee);
    int resurrectOnSight(const QString &owner, const ActiveE2ee *activeE2ee);
    void push(const QString &owner, const ActiveE2ee *activeE2ee, int &pushed, int &failures);
    void reconcileDeletions(const QString &owner, const ActiveE2ee *activeE2ee);

    SyncRemote &m_remote;
    StoreGate m_gate;
    std::function<QDateTime()> m_clock;
    std::function<QString()> m_ownerId;
    int m_throttleMs;
    E2eeSyncContext *m_e2ee = nullptr;
    // The tasks this run changed for the server, said once at its end.
    QStringList m_touched;
};
