#include "synccoordinator.h"

#include "taskstore.h"

#include <QCoreApplication>
#include <QSet>

SyncWorker::SyncWorker(const QString &baseUrl, TokenStore *tokens, SyncSession *session, StoreGate gate,
                       std::function<QDateTime()> clock, int throttleMs)
    : m_tokens(tokens), m_session(session), m_gate(std::move(gate)), m_clock(std::move(clock)), m_throttleMs(throttleMs),
      m_api(baseUrl, [session] { return session->token(); }, this), m_auth(m_api, *tokens, *session, m_clock) {}

// A request waits with this thread's events still being answered, so a
// second call can arrive while the first is under way. It is put in line
// and taken once the first has finished.
void SyncWorker::post(std::function<void()> job) {
    m_jobs.enqueue(std::move(job));
    if (m_working)
        return;
    m_working = true;
    while (!m_jobs.isEmpty())
        m_jobs.dequeue()();
    m_working = false;
}

void SyncWorker::load() {
    post([this] {
        m_auth.load();
        emit loaded();
    });
}

void SyncWorker::begin(const QString &provider) {
    post([this, provider] {
        try {
            emit browse(m_auth.begin(provider));
        } catch (const NetworkError &) {
            emit signInFailed(QStringLiteral("offline"));
        } catch (const SyncError &) {
            emit signInFailed(QStringLiteral("refused"));
        }
    });
}

void SyncWorker::complete(const QUrl &callback) {
    post([this, callback] {
        // A return with no sign-in under way is someone else's, or late.
        if (!m_auth.pending())
            return;
        try {
            const AuthResult result = m_auth.complete(callback);
            emit signedIn(result.userId, result.email);
        } catch (const NetworkError &) {
            m_auth.cancel();
            emit signInFailed(QStringLiteral("offline"));
        } catch (const SyncError &) {
            m_auth.cancel();
            emit signInFailed(QStringLiteral("refused"));
        }
    });
}

void SyncWorker::cancel() {
    post([this] { m_auth.cancel(); });
}

void SyncWorker::forget() {
    post([this] {
        m_auth.cancel();
        // The window has already let go of the token; a sign-in made since
        // is not this sign-out's to forget.
        if (m_session->token().isEmpty())
            m_tokens->clear();
    });
}

void SyncWorker::run(bool byUser) {
    post([this, byUser] {
        m_auth.ensureFreshToken();
        const QString token = m_session->token();
        SyncEngine engine(m_api, m_gate, m_clock, [this] { return m_session->syncOwner(); }, m_throttleMs);
        const SyncResult result = engine.run(byUser);
        // Only the server refusing the token ends the session, and only
        // if that token is still the one held.
        if (result.sessionRefused && m_session->replaceIf(token, QString()))
            m_tokens->clear();
        emit ran(result);
    });
}

SyncCoordinator::SyncCoordinator(TaskStore *store, Options options, QObject *parent)
    : QObject(parent), m_store(store), m_options(std::move(options)) {
    qRegisterMetaType<SyncResult>();
    if (!m_options.clock)
        m_options.clock = [] { return QDateTime::currentDateTimeUtc(); };
    if (!m_options.tokens || !store->isOpen())
        return;

    // The sync's thread reaches the store here, on the store's own thread,
    // and waits for the answer.
    StoreGate gate = [this](const std::function<void(TaskStore &)> &work) {
        if (m_closing)
            throw StaleSyncSession();
        QMetaObject::invokeMethod(this, [&] { work(*m_store); }, Qt::BlockingQueuedConnection);
    };
    m_worker = new SyncWorker(m_options.baseUrl, m_options.tokens, &m_session, std::move(gate), m_options.clock,
                              m_options.throttleMs);
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &SyncWorker::loaded, this, [this] {
        adopt();
        emit changed();
    });
    connect(m_worker, &SyncWorker::browse, this, [this](const QUrl &page) {
        if (!m_signingIn)
            return;
        if (!m_options.openBrowser || !m_options.openBrowser(page)) {
            m_signingIn = false;
            m_problem = QStringLiteral("browser");
            QMetaObject::invokeMethod(m_worker, &SyncWorker::cancel);
            emit changed();
        }
    });
    connect(m_worker, &SyncWorker::signInFailed, this, [this](const QString &kind) {
        if (!m_signingIn)
            return;
        m_signingIn = false;
        m_problem = kind;
        emit changed();
    });
    connect(m_worker, &SyncWorker::signedIn, this, [this](const QString &, const QString &email) {
        // Called off while the server was answering: the sign-in is not kept.
        if (!m_signingIn) {
            m_session.set(QString());
            QMetaObject::invokeMethod(m_worker, &SyncWorker::forget);
            return;
        }
        m_signingIn = false;
        m_expired = false;
        m_problem.clear();
        m_last = {};
        m_store->setSetting(QStringLiteral("sync.email"), email);
        m_store->setSetting(QStringLiteral("sync.session"), QStringLiteral("1"));
        // A delete made while signed out stays on this device: what it
        // deleted comes back from the server, where it still is.
        m_store->rememberResurrectOnSight(m_store->dropQueuedDeletes());
        adopt();
        emit changed();
    });
    connect(m_worker, &SyncWorker::ran, this, &SyncCoordinator::onRan);
    m_thread.start();

    // A change here is sent shortly after, once the typing has stopped.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(m_options.debounceMs);
    connect(&m_debounce, &QTimer::timeout, this, [this] { request(false); });
    connect(m_store, &TaskStore::changed, this, [this] {
        count();
        if (signedIn() && m_pending > 0)
            m_debounce.start();
        emit changed();
    });
    // With no word from the server when another device writes, the window
    // in front asks every two minutes. Out of sight, nothing asks.
    m_cadence.setInterval(m_options.cadenceMs);
    connect(&m_cadence, &QTimer::timeout, this, [this] { request(false); });

    for (const SyncHistoryEntry &entry : m_store->history()) {
        if (entry.status == QLatin1String("error"))
            continue;
        m_lastSynced = QDateTime::fromMSecsSinceEpoch(entry.timestamp, QTimeZone::UTC);
        break;
    }
    count();
}

SyncCoordinator::~SyncCoordinator() {
    if (!m_worker)
        return;
    // A run under way stops at its next step. Its thread may be waiting
    // on this one for the store, so those calls are answered until it ends.
    m_closing = true;
    m_thread.quit();
    while (!m_thread.wait(10))
        QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

void SyncCoordinator::start() {
    // The keyring is asked only when a sign-in was kept in it: someone who
    // never signs in is never asked to unlock it.
    if (m_worker && m_store->setting(QStringLiteral("sync.session")) == QLatin1String("1"))
        QMetaObject::invokeMethod(m_worker, &SyncWorker::load);
}

QString SyncCoordinator::email() const {
    return m_account == Account::None ? QString() : m_store->setting(QStringLiteral("sync.email"));
}

int SyncCoordinator::localTasks() const {
    return asking() ? static_cast<int>(m_store->tasks().size()) : 0;
}

QString SyncCoordinator::health() const {
    if (m_expired)
        return QStringLiteral("expired");
    if (!signedIn())
        return {};
    if (m_last.offline)
        return QStringLiteral("offline");
    if (m_failed > 0)
        return QStringLiteral("failed");
    if (m_stale)
        return QStringLiteral("stale");
    if (!m_last.error.isEmpty())
        return QStringLiteral("error");
    return QStringLiteral("ok");
}

void SyncCoordinator::count() {
    const TaskStore::QueueSummary waiting = m_store->queueSummary();
    m_pending = waiting.pending;
    m_failed = waiting.failed;
    // A change that has waited over an hour says the sync is not getting
    // through.
    m_stale = waiting.pending > 0 && waiting.oldestPending < m_options.clock().toMSecsSinceEpoch() - 3600 * 1000;
}

void SyncCoordinator::signIn(const QString &provider) {
    if (!m_worker || m_account != Account::None || m_signingIn)
        return;
    m_signingIn = true;
    m_problem.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, provider] { worker->begin(provider); });
}

void SyncCoordinator::cancelSignIn() {
    if (!m_signingIn)
        return;
    m_signingIn = false;
    QMetaObject::invokeMethod(m_worker, &SyncWorker::cancel);
    emit changed();
}

void SyncCoordinator::openUrl(const QUrl &url) {
    if (!m_worker || !m_signingIn || url.scheme() != QLatin1String("gsd") || url.host() != QLatin1String("oauth-callback"))
        return;
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, url] { worker->complete(url); });
}

// Settles whose tasks are on this device before anything syncs. The same
// account as before, or the first there has been, changes nothing. Another
// account with tasks here is the person's to decide.
void SyncCoordinator::adopt() {
    const QString owner = m_session.ownerId();
    if (owner.isEmpty())
        return;
    const QString previous = m_store->syncOwner();
    if (previous != owner) {
        if (!previous.isEmpty() && !m_store->tasks().isEmpty()) {
            m_account = Account::Deciding;
            return;
        }
        // The cursor of another account would hide this one's older tasks.
        if (!previous.isEmpty())
            m_store->setSyncCursor(QString());
        m_store->setSyncOwner(owner);
    }
    confirm();
}

void SyncCoordinator::answer(const QString &choice) {
    if (m_account != Account::Deciding)
        return;
    const QString owner = m_session.ownerId();
    if (choice == QLatin1String("keep")) {
        m_store->setSyncCursor(QString());
        // A task that was synced with the other account has nothing
        // waiting, and would read as deleted on the server. A change that
        // waits protects it until it is sent.
        QSet<QString> queued;
        for (const QueueItem &item : m_store->pendingQueue() + m_store->failedQueue())
            queued << item.taskId;
        for (const Task &task : m_store->tasks())
            if (!queued.contains(task.id))
                m_store->enqueueUpdate(task);
    } else if (choice == QLatin1String("fresh")) {
        QStringList gone;
        for (const Task &task : m_store->tasks())
            gone << task.id;
        if (!m_store->eraseTasks())
            return;
        m_store->announceRemote(gone);
    } else {
        signOut();
        return;
    }
    // Last, so that a choice cut short is asked again.
    m_store->setSyncOwner(owner);
    confirm();
    emit changed();
}

void SyncCoordinator::confirm() {
    m_session.confirm();
    m_account = Account::In;
    m_store->requeueFailed();
    count();
    if (m_active)
        m_cadence.start();
    request(false);
}

void SyncCoordinator::signOut() {
    if (!m_worker)
        return;
    m_account = Account::None;
    m_expired = false;
    m_signingIn = false;
    m_problem.clear();
    m_last = {};
    m_debounce.stop();
    m_cadence.stop();
    // Let go of here at once, so a run under way stops before its next
    // write; the keyring follows.
    m_session.set(QString());
    m_store->setSetting(QStringLiteral("sync.email"), QString());
    m_store->setSetting(QStringLiteral("sync.session"), QString());
    QMetaObject::invokeMethod(m_worker, &SyncWorker::abort);
    QMetaObject::invokeMethod(m_worker, &SyncWorker::forget);
    emit changed();
}

void SyncCoordinator::syncNow() {
    if (!signedIn())
        return;
    // What was given up on is tried again when the person asks.
    m_store->requeueFailed();
    count();
    request(true);
}

void SyncCoordinator::setActive(bool active) {
    if (m_active == active)
        return;
    m_active = active;
    if (!active) {
        m_cadence.stop();
        return;
    }
    if (!signedIn())
        return;
    m_cadence.start();
    // Coming back to the window is a moment to catch up, unless that has
    // only just been done.
    if (!m_lastAttempt.isValid() || m_lastAttempt.secsTo(m_options.clock()) >= 30) {
        m_store->requeueFailed();
        request(false);
    }
}

void SyncCoordinator::request(bool byUser) {
    if (!signedIn())
        return;
    if (m_busy) {
        m_again = true;
        return;
    }
    m_busy = true;
    m_debounce.stop();
    m_lastAttempt = m_options.clock();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, byUser] { worker->run(byUser); });
}

void SyncCoordinator::onRan(const SyncResult &result) {
    m_busy = false;
    // Signed out, or signed in anew, while it ran: its word is about a
    // session that is no more.
    if (m_account != Account::In) {
        m_again = false;
        emit changed();
        return;
    }
    m_last = result;
    if (m_session.token().isEmpty()) {
        // The server ended the session. The tasks stay, and so do the
        // changes that wait, for the next sign-in.
        m_account = Account::None;
        m_expired = true;
        m_cadence.stop();
        m_again = false;
        m_store->setSetting(QStringLiteral("sync.session"), QString());
    }
    count();
    if (result.clean()) {
        m_lastSynced = m_options.clock();
        emit ranClean();
    }
    emit changed();
    if (m_again) {
        m_again = false;
        request(false);
    }
}
