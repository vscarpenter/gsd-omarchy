#pragma once

#include "accountdeleter.h"
#include "e2eevault.h"
#include "realtime.h"
#include "syncauth.h"
#include "syncengine.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QObject>
#include <QQueue>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <atomic>

class TaskStore;

enum class SignOutEverywhereOutcome { AllEnded, LocalOnly, Failed };

Q_DECLARE_METATYPE(SyncResult)
Q_DECLARE_METATYPE(SignOutEverywhereOutcome)
Q_DECLARE_METATYPE(E2eeStatus)
Q_DECLARE_METATYPE(E2eeProgress)

// What the sync does on a thread of its own, since each of its steps waits
// on the network or the keyring. One thing at a time: what is asked for
// while another is under way waits its turn.
class SyncWorker : public QObject {
    Q_OBJECT

public:
    SyncWorker(const QString &baseUrl, TokenStore *tokens, E2eeKeyStore *e2eeKeys, DeviceOwnerAuth *deviceAuth,
               SyncSession *session, StoreGate gate, std::function<QDateTime()> clock, int throttleMs);

public slots:
    void load();
    void begin(const QString &provider);
    void complete(const QUrl &callback);
    void cancel();
    void run(bool byUser);
    void deleteAccount(bool eraseLocal);
    void revokeSessions();
    void forget();
    void e2eeRefresh();
    void e2eeEnable(const QString &passphrase);
    void e2eeResumeMigration(const QString &passphrase, const QString &recoveryKey);
    void e2eeAbortMigration();
    void e2eeUnlock(const QString &passphrase, const QString &recoveryKey);
    void e2eeChangePassphrase(const QString &currentPassphrase, const QString &newPassphrase);
    void e2eeResetPassphraseOnDevice(const QString &newPassphrase);
    void e2eeRegenerateRecoveryKey();
    void e2eeExportMcpKey();
    void e2eeRotateDek(const QString &newPassphrase, bool revokeOtherSessions);
    void e2eeAbortRotation();
    void e2eeResetVault(const QString &newPassphrase);
    void e2eeAcknowledgeVaultChanged(const QString &passphrase, const QString &recoveryKey);
    // Ends the request that is waited on, if any.
    void abort() { m_api.abort(); }

signals:
    void loaded();
    void browse(const QUrl &page);
    void signInFailed(const QString &kind);
    void signedIn(const QString &userId, const QString &email);
    void ran(const SyncResult &result);
    void accountDeleted(DeleteAccountOutcome outcome, bool eraseLocal);
    void sessionsRevoked(SignOutEverywhereOutcome outcome);
    void e2eeStatusChanged(const E2eeStatus &status);
    void e2eeProgressChanged(const E2eeProgress &progress);
    void e2eeActionFinished(bool ok, const QString &error, const QString &recoveryKey,
                            const QString &exportedMcpJson, bool triggerSync);

private:
    void post(std::function<void()> job);
    E2eeVaultManager makeVaultManager();

    TokenStore *m_tokens;
    E2eeKeyStore *m_e2eeKeys;
    DeviceOwnerAuth *m_deviceAuth;
    SyncSession *m_session;
    StoreGate m_gate;
    std::function<QDateTime()> m_clock;
    int m_throttleMs;
    PocketBaseApi m_api;
    SyncAuth m_auth;
    QQueue<std::function<void()>> m_jobs;
    bool m_working = false;
};

// The sync as the window knows it: who is signed in, how the sync is
// doing, and when it runs. It runs after a sign-in, shortly after a change
// here, when the window is returned to, every two minutes while the window
// is in front, and when asked. With the window in front it also listens to
// the server, which says at once what another device changed.
class SyncCoordinator : public QObject {
    Q_OBJECT
    // False for a run on a file of the user's choosing, which never syncs.
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool signedIn READ signedIn NOTIFY changed)
    Q_PROPERTY(QString email READ email NOTIFY changed)
    // The browser has been sent off, and has not come back yet.
    Q_PROPERTY(bool signingIn READ signingIn NOTIFY changed)
    // Why the last sign-in did not happen: "offline", "browser", "refused" or nothing.
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    // The sign-in is for another account than the tasks here were synced
    // with, and the person has yet to say what becomes of them.
    Q_PROPERTY(bool asking READ asking NOTIFY changed)
    Q_PROPERTY(int localTasks READ localTasks NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    // "ok", "offline", "expired", "failed", "stale", "error", or nothing when signed out.
    Q_PROPERTY(QString health READ health NOTIFY changed)
    Q_PROPERTY(int pending READ pending NOTIFY changed)
    Q_PROPERTY(int failed READ failed NOTIFY changed)
    Q_PROPERTY(QDateTime lastSynced READ lastSynced NOTIFY changed)
    // The same in milliseconds since 1970, and 0 for never.
    Q_PROPERTY(double lastSyncedMs READ lastSyncedMs NOTIFY changed)
    // Recent sync runs (up to 50, newest first) and totals across all
    // retained runs.
    Q_PROPERTY(QVariantList history READ history NOTIFY historyChanged)
    Q_PROPERTY(QVariantMap historyStats READ historyStats NOTIFY historyChanged)
    Q_PROPERTY(int historyCount READ historyCount NOTIFY historyChanged)
    // Account deletion is under way, or why the last attempt did not finish:
    // "expired", "partial-auth", "partial-retry", "failed", "local-incomplete", or nothing.
    Q_PROPERTY(bool deletingAccount READ deletingAccount NOTIFY changed)
    Q_PROPERTY(QString deletionProblem READ deletionProblem NOTIFY changed)
    // Auto-sync background triggers, periodic interval in minutes, per-item
    // failed queue entries, and server-wide session revocation state.
    Q_PROPERTY(bool autoSync READ autoSync WRITE setAutoSync NOTIFY changed)
    Q_PROPERTY(int syncIntervalMinutes READ syncIntervalMinutes WRITE setSyncIntervalMinutes NOTIFY changed)
    Q_PROPERTY(QVariantList failedItems READ failedItems NOTIFY changed)
    Q_PROPERTY(bool signingOutEverywhere READ signingOutEverywhere NOTIFY changed)
    // End-to-end encryption (`GSD-E2EE-v1`) live state and actions.
    Q_PROPERTY(QString e2eeState READ e2eeState NOTIFY changed)
    Q_PROPERTY(bool e2eePaused READ e2eePaused NOTIFY changed)
    Q_PROPERTY(bool e2eeAlarm READ e2eeAlarm NOTIFY changed)
    Q_PROPERTY(bool e2eeEnrollEnabled READ e2eeEnrollEnabled NOTIFY changed)
    Q_PROPERTY(QString e2eeAccountMode READ e2eeAccountMode NOTIFY changed)
    Q_PROPERTY(int e2eeKeyVersion READ e2eeKeyVersion NOTIFY changed)
    Q_PROPERTY(bool e2eeBusy READ e2eeBusy NOTIFY changed)
    Q_PROPERTY(QString e2eeError READ e2eeError NOTIFY changed)
    Q_PROPERTY(int e2eeProgressCompleted READ e2eeProgressCompleted NOTIFY changed)
    Q_PROPERTY(int e2eeProgressTotal READ e2eeProgressTotal NOTIFY changed)
    Q_PROPERTY(QString e2eeRecoveryKey READ e2eeRecoveryKey NOTIFY changed)
    Q_PROPERTY(bool e2eeCanResetOnDevice READ e2eeCanResetOnDevice CONSTANT)

public:
    struct Options {
        QString baseUrl = QStringLiteral("https://api.vinny.io");
        // Where the sign-in is kept. With none, there is no sync.
        TokenStore *tokens = nullptr;
        // Where the unlocked E2EE DEK is kept (optional; defaults to in-memory store).
        E2eeKeyStore *e2eeKeys = nullptr;
        // Optional OS device-owner verification (Polkit `auth_self` on Linux).
        DeviceOwnerAuth *deviceAuth = nullptr;
        std::function<QDateTime()> clock;
        std::function<bool(const QUrl &)> openBrowser;
        int debounceMs = 1500;
        int cadenceMs = 120000;
        int throttleMs = 100;
        // Whether to listen for what other devices change, how long to
        // wait before the first try at a stream that ended (each try
        // after waits twice as long, to thirty times this at most), and
        // how long the stream stays once the window is no longer in front.
        bool realtime = true;
        int reconnectMs = 1000;
        int lingerMs = 5 * 60 * 1000;
    };

    SyncCoordinator(TaskStore *store, Options options, QObject *parent = nullptr);
    ~SyncCoordinator() override;

    // Reads the sign-in kept from the last run, and syncs if there is one.
    void start();

    bool available() const { return m_worker != nullptr; }
    bool signedIn() const { return m_account == Account::In; }
    QString email() const;
    bool signingIn() const { return m_signingIn; }
    QString problem() const { return m_problem; }
    bool asking() const { return m_account == Account::Deciding; }
    int localTasks() const;
    bool busy() const { return m_busy; }
    QString health() const;
    int pending() const { return m_pending; }
    int failed() const { return m_failed; }
    QDateTime lastSynced() const { return m_lastSynced; }
    double lastSyncedMs() const { return m_lastSynced.isValid() ? static_cast<double>(m_lastSynced.toMSecsSinceEpoch()) : 0; }
    QVariantList history() const { return m_history; }
    QVariantMap historyStats() const { return m_historyStats; }
    int historyCount() const { return m_historyStats.value(QStringLiteral("totalSyncs")).toInt(); }
    bool deletingAccount() const { return m_deletingAccount; }
    QString deletionProblem() const { return m_deletionProblem; }
    bool autoSync() const;
    void setAutoSync(bool on);
    int syncIntervalMinutes() const;
    void setSyncIntervalMinutes(int minutes);
    QVariantList failedItems() const;
    bool signingOutEverywhere() const { return m_signingOutEverywhere; }
    QString e2eeState() const { return m_e2eeKnown ? m_e2eeStatus.stateName() : QString(); }
    bool e2eePaused() const { return m_e2eeKnown && m_e2eeStatus.pausesSync(); }
    bool e2eeAlarm() const { return m_e2eeKnown && m_e2eeStatus.isSecurityAlarm(); }
    bool e2eeEnrollEnabled() const { return m_e2eeKnown && m_e2eeStatus.enrollEnabled; }
    QString e2eeAccountMode() const { return m_e2eeStatus.accountMode; }
    int e2eeKeyVersion() const { return m_e2eeStatus.keyVersion; }
    bool e2eeBusy() const { return m_e2eeBusy; }
    QString e2eeError() const { return m_e2eeError; }
    int e2eeProgressCompleted() const { return m_e2eeProgress.completed; }
    int e2eeProgressTotal() const { return m_e2eeProgress.total; }
    QString e2eeRecoveryKey() const { return m_e2eeRecoveryKey; }
    bool e2eeCanResetOnDevice() const { return m_deviceAuthAvailable; }

    Q_INVOKABLE void signIn(const QString &provider);
    Q_INVOKABLE void cancelSignIn();
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void signOutEverywhere();
    Q_INVOKABLE bool copyAuthToken() const;
    Q_INVOKABLE QString retryFailedItem(qint64 queueId);
    Q_INVOKABLE QString dismissFailedItem(qint64 queueId);
    Q_INVOKABLE void syncNow();
    Q_INVOKABLE void clearHistory();
    Q_INVOKABLE void deleteAccount(bool eraseLocal);
    Q_INVOKABLE void e2eeEnable(const QString &passphrase);
    Q_INVOKABLE void e2eeUnlock(const QString &passphrase, const QString &recoveryKey);
    Q_INVOKABLE void e2eeResumeMigration(const QString &passphrase, const QString &recoveryKey);
    Q_INVOKABLE void e2eeAbortMigration();
    Q_INVOKABLE void e2eeChangePassphrase(const QString &currentPassphrase, const QString &newPassphrase);
    Q_INVOKABLE void e2eeResetPassphraseOnDevice(const QString &newPassphrase);
    Q_INVOKABLE void e2eeRegenerateRecoveryKey();
    Q_INVOKABLE void e2eeCopyMcpKey();
    Q_INVOKABLE void e2eeRotateDek(const QString &newPassphrase, bool revokeOtherSessions);
    Q_INVOKABLE void e2eeAbortRotation();
    Q_INVOKABLE void e2eeResetVault(const QString &newPassphrase);
    Q_INVOKABLE void e2eeAcknowledgeVaultChanged(const QString &passphrase, const QString &recoveryKey);
    Q_INVOKABLE void e2eeDismissRecoveryKey();
    Q_INVOKABLE void e2eeCopyRecoveryKey() const;
    // What becomes of the tasks here under another account: "keep" sends
    // them to it, "fresh" erases them from this device, and "cancel"
    // signs out again.
    Q_INVOKABLE void answer(const QString &choice);

public slots:
    // An address the desktop handed to the app: the browser's return.
    void openUrl(const QUrl &url);
    // Whether the window is in front.
    void setActive(bool active);
    // The network is back, or the machine has woken: a moment to catch up
    // and to listen again, without waiting out a retry.
    void networkRegained();
    void sleeping(bool goingToSleep);

signals:
    void changed();
    void historyChanged();
    // A run that left this device as fresh as the server.
    void ranClean();
    // The cloud account was deleted; erasedLocal says whether this device's
    // tasks and views were erased too.
    void accountDeleted(bool erasedLocal);
    // Result of "Sign out of all devices": signedOut is false when the server
    // call failed and this device remained signed in; otherSessionsEnded is
    // false when the server lacks `/api/gsd/sessions` (404).
    void everywhereSignOutFinished(bool signedOut, bool otherSessionsEnded);
    void e2eeNotice(const QString &message);

private:
    enum class Account { None, Deciding, In };

    void adopt();
    void confirm();
    void catchUp();
    bool listens() const;
    void listen();
    void stopListening();
    void request(bool byUser);
    void count();
    void refreshHistory();
    void applyCadenceInterval();
    void onRan(const SyncResult &result);
    void onAccountDeleted(DeleteAccountOutcome outcome, bool eraseLocal);
    void onSessionsRevoked(SignOutEverywhereOutcome outcome);
    void onE2eeStatusChanged(const E2eeStatus &status);
    void onE2eeActionFinished(bool ok, const QString &error, const QString &recoveryKey,
                              const QString &exportedMcpJson, bool triggerSync);

    TaskStore *m_store;
    Options m_options;
    MemoryE2eeKeyStore m_fallbackE2eeKeys;
    E2eeKeyStore *m_e2eeKeys = nullptr;
    bool m_deviceAuthAvailable = false;
    E2eeStatus m_e2eeStatus;
    bool m_e2eeKnown = false;
    bool m_e2eeBusy = false;
    QString m_e2eeError;
    E2eeProgress m_e2eeProgress;
    QString m_e2eeRecoveryKey;
    SyncSession m_session;
    QThread m_thread;
    SyncWorker *m_worker = nullptr;
    std::atomic<bool> m_closing{false};
    Account m_account = Account::None;
    bool m_signingIn = false;
    bool m_deletingAccount = false;
    bool m_signingOutEverywhere = false;
    bool m_expired = false;
    QString m_problem;
    QString m_deletionProblem;
    bool m_busy = false;
    bool m_again = false;
    bool m_active = false;
    SyncResult m_last;
    int m_pending = 0;
    int m_failed = 0;
    bool m_stale = false;
    QDateTime m_lastSynced;
    QDateTime m_lastAttempt;
    QVariantList m_history;
    QVariantMap m_historyStats;
    QTimer m_debounce;
    QTimer m_cadence;
    // The server's word of what other devices change, while the window is
    // in front and a while after.
    RealtimeClient *m_realtime = nullptr;
    QTimer m_reconnect;
    QTimer m_linger;
    int m_backoffMs = 0;
    QElapsedTimer m_streamUp;
    // A sync that waits for the stream's first word, so that nothing
    // falls between what the sync lists and what the stream then says.
    bool m_syncAwaitsStream = false;
};
