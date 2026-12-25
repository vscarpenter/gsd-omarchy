#pragma once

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

Q_DECLARE_METATYPE(SyncResult)

// What the sync does on a thread of its own, since each of its steps waits
// on the network or the keyring. One thing at a time: what is asked for
// while another is under way waits its turn.
class SyncWorker : public QObject {
    Q_OBJECT

public:
    SyncWorker(const QString &baseUrl, TokenStore *tokens, SyncSession *session, StoreGate gate,
               std::function<QDateTime()> clock, int throttleMs);

public slots:
    void load();
    void begin(const QString &provider);
    void complete(const QUrl &callback);
    void cancel();
    void run(bool byUser);
    void forget();
    // Ends the request that is waited on, if any.
    void abort() { m_api.abort(); }

signals:
    void loaded();
    void browse(const QUrl &page);
    void signInFailed(const QString &kind);
    void signedIn(const QString &userId, const QString &email);
    void ran(const SyncResult &result);

private:
    void post(std::function<void()> job);

    TokenStore *m_tokens;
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

public:
    struct Options {
        QString baseUrl = QStringLiteral("https://api.vinny.io");
        // Where the sign-in is kept. With none, there is no sync.
        TokenStore *tokens = nullptr;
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

    Q_INVOKABLE void signIn(const QString &provider);
    Q_INVOKABLE void cancelSignIn();
    Q_INVOKABLE void signOut();
    Q_INVOKABLE void syncNow();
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
    // A run that left this device as fresh as the server.
    void ranClean();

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
    void onRan(const SyncResult &result);

    TaskStore *m_store;
    Options m_options;
    SyncSession m_session;
    QThread m_thread;
    SyncWorker *m_worker = nullptr;
    std::atomic<bool> m_closing{false};
    Account m_account = Account::None;
    bool m_signingIn = false;
    bool m_expired = false;
    QString m_problem;
    bool m_busy = false;
    bool m_again = false;
    bool m_active = false;
    SyncResult m_last;
    int m_pending = 0;
    int m_failed = 0;
    bool m_stale = false;
    QDateTime m_lastSynced;
    QDateTime m_lastAttempt;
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
