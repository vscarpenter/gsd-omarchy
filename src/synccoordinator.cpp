#include "synccoordinator.h"

#include "taskstore.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QSet>

SyncWorker::SyncWorker(const QString &baseUrl, TokenStore *tokens, E2eeKeyStore *e2eeKeys,
                       DeviceOwnerAuth *deviceAuth, SyncSession *session, StoreGate gate,
                       std::function<QDateTime()> clock, int throttleMs)
    : m_tokens(tokens), m_e2eeKeys(e2eeKeys), m_deviceAuth(deviceAuth), m_session(session), m_gate(std::move(gate)),
      m_clock(std::move(clock)), m_throttleMs(throttleMs),
      m_api(baseUrl, [session] { return session->token(); }, this), m_auth(m_api, *tokens, *session, m_clock) {}

E2eeVaultManager SyncWorker::makeVaultManager() {
    return E2eeVaultManager(
        m_api, *m_e2eeKeys, m_gate, m_clock, [this] { return m_session->syncOwner(); },
        [this](const QString &freshToken) {
            m_session->set(freshToken);
            m_tokens->save(freshToken);
        });
}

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
        if (m_session->token().isEmpty()) {
            m_tokens->clear();
            if (m_e2eeKeys)
                m_e2eeKeys->clear();
        }
    });
}

void SyncWorker::run(bool byUser) {
    post([this, byUser] {
        m_auth.ensureFreshToken();
        const QString token = m_session->token();
        E2eeSyncContext e2eeCtx;
        e2eeCtx.keyStore = m_e2eeKeys;
        e2eeCtx.onStatusEvaluated = [this](const E2eeStatus &st) { emit e2eeStatusChanged(st); };
        SyncEngine engine(m_api, m_gate, m_clock, [this] { return m_session->syncOwner(); }, m_throttleMs,
                          m_e2eeKeys ? &e2eeCtx : nullptr);
        const SyncResult result = engine.run(byUser);
        // Only the server refusing the token ends the session, and only
        // if that token is still the one held.
        if (result.sessionRefused && m_session->replaceIf(token, QString())) {
            m_tokens->clear();
            if (m_e2eeKeys)
                m_e2eeKeys->clear();
        }
        emit ran(result);
    });
}

void SyncWorker::e2eeRefresh() {
    post([this] {
        if (!m_e2eeKeys)
            return;
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            emit e2eeStatusChanged(mgr.refreshStatus());
        } catch (...) {
        }
    });
}

void SyncWorker::e2eeEnable(const QString &passphrase) {
    post([this, passphrase] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            const auto res = mgr.enableAndMigrate(
                passphrase, [this](const E2eeProgress &p) { emit e2eeProgressChanged(p); });
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, res.recoveryKey, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeResumeMigration(const QString &passphrase, const QString &recoveryKey) {
    post([this, passphrase, recoveryKey] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.resumeMigration(passphrase, recoveryKey,
                                [this](const E2eeProgress &p) { emit e2eeProgressChanged(p); });
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeAbortMigration() {
    post([this] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.abortMigration();
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeUnlock(const QString &passphrase, const QString &recoveryKey) {
    post([this, passphrase, recoveryKey] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.unlock(passphrase, recoveryKey);
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeChangePassphrase(const QString &currentPassphrase, const QString &newPassphrase) {
    post([this, currentPassphrase, newPassphrase] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.changePassphrase(currentPassphrase, newPassphrase);
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, false);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeResetPassphraseOnDevice(const QString &newPassphrase) {
    post([this, newPassphrase] {
        try {
            if (!m_deviceAuth || !m_deviceAuth->isAvailable()) {
                emit e2eeActionFinished(false, QStringLiteral("Device authentication is not available on this installation."),
                                        {}, {}, false);
                return;
            }
            if (!m_deviceAuth->authorize()) {
                emit e2eeActionFinished(false, QStringLiteral("Authentication cancelled."), {}, {}, false);
                return;
            }
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.resetPassphraseFromUnlockedDevice(newPassphrase);
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, false);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeRegenerateRecoveryKey() {
    post([this] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            const auto res = mgr.regenerateRecoveryKey();
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, res.recoveryKey, {}, false);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeExportMcpKey() {
    post([this] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            const QString exported = mgr.exportMcpKeyJson();
            emit e2eeActionFinished(true, {}, {}, exported, false);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeRotateDek(const QString &newPassphrase, bool revokeOtherSessions) {
    post([this, newPassphrase, revokeOtherSessions] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            const auto res = mgr.rotateDek(
                newPassphrase, revokeOtherSessions,
                [this](const E2eeProgress &p) { emit e2eeProgressChanged(p); });
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, res.recoveryKey, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeAbortRotation() {
    post([this] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.abortRotation();
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeResetVault(const QString &newPassphrase) {
    post([this, newPassphrase] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            const auto res = mgr.resetVault(newPassphrase);
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, res.recoveryKey, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::e2eeAcknowledgeVaultChanged(const QString &passphrase, const QString &recoveryKey) {
    post([this, passphrase, recoveryKey] {
        try {
            m_auth.ensureFreshToken();
            auto mgr = makeVaultManager();
            mgr.acknowledgeVaultChanged(passphrase, recoveryKey);
            emit e2eeStatusChanged(mgr.refreshStatus());
            emit e2eeActionFinished(true, {}, {}, {}, true);
        } catch (const std::exception &err) {
            emit e2eeActionFinished(false, QString::fromStdString(err.what()), {}, {}, false);
        }
    });
}

void SyncWorker::deleteAccount(bool eraseLocal) {
    post([this, eraseLocal] {
        m_auth.ensureFreshToken();
        const QString token = m_session->token();
        const std::optional<Jwt::Payload> payload = Jwt::decode(token);
        if (token.isEmpty() || !payload) {
            emit accountDeleted(DeleteAccountOutcome::SessionExpired, eraseLocal);
            return;
        }
        const DeleteAccountOutcome outcome = AccountDeleter::run(m_api, payload->userId, m_throttleMs);
        if (outcome != DeleteAccountOutcome::Failed && m_session->replaceIf(token, QString())) {
            m_tokens->clear();
            if (m_e2eeKeys)
                m_e2eeKeys->clear();
        }
        emit accountDeleted(outcome, eraseLocal);
    });
}

void SyncWorker::revokeSessions() {
    post([this] {
        try {
            m_auth.ensureFreshToken();
        } catch (...) {
            // Proceed with the current token so revokeAllSessions can distinguish
            // a rotated session (401 on an unexpired token) from offline failure.
        }
        const QString token = m_session->token();
        if (token.isEmpty()) {
            emit sessionsRevoked(SignOutEverywhereOutcome::AllEnded);
            return;
        }
        const std::optional<Jwt::Payload> payload = Jwt::decode(token);
        const bool unexpired = payload.has_value() && payload->expiresAt > m_clock();
        try {
            m_api.revokeAllSessions();
            if (m_session->replaceIf(token, QString())) {
                m_tokens->clear();
                if (m_e2eeKeys)
                    m_e2eeKeys->clear();
            }
            emit sessionsRevoked(SignOutEverywhereOutcome::AllEnded);
        } catch (const HttpError &err) {
            if (err.code == 404) {
                if (m_session->replaceIf(token, QString())) {
                    m_tokens->clear();
                    if (m_e2eeKeys)
                        m_e2eeKeys->clear();
                }
                emit sessionsRevoked(SignOutEverywhereOutcome::LocalOnly);
                return;
            }
            emit sessionsRevoked(SignOutEverywhereOutcome::Failed);
        } catch (const Unauthorized &err) {
            if (err.code == 401 && unexpired) {
                if (m_session->replaceIf(token, QString())) {
                    m_tokens->clear();
                    if (m_e2eeKeys)
                        m_e2eeKeys->clear();
                }
                emit sessionsRevoked(SignOutEverywhereOutcome::AllEnded);
                return;
            }
            emit sessionsRevoked(SignOutEverywhereOutcome::Failed);
        } catch (const SyncError &) {
            emit sessionsRevoked(SignOutEverywhereOutcome::Failed);
        }
    });
}

SyncCoordinator::SyncCoordinator(TaskStore *store, Options options, QObject *parent)
    : QObject(parent), m_store(store), m_options(std::move(options)) {
    qRegisterMetaType<SyncResult>();
    qRegisterMetaType<DeleteAccountOutcome>();
    qRegisterMetaType<SignOutEverywhereOutcome>();
    qRegisterMetaType<E2eeStatus>();
    qRegisterMetaType<E2eeProgress>();
    m_e2eeKeys = m_options.e2eeKeys ? m_options.e2eeKeys : &m_fallbackE2eeKeys;
    m_deviceAuthAvailable = m_options.deviceAuth && m_options.deviceAuth->isAvailable();
    if (!m_options.clock)
        m_options.clock = [] { return QDateTime::currentDateTimeUtc(); };
    refreshHistory();
    if (!m_options.tokens || !store->isOpen())
        return;

    // The sync's thread reaches the store here, on the store's own thread,
    // and waits for the answer. A `gsd` command may write to the file at any
    // point in a run, so the store catches up before each step. The queue is
    // read from the file, and a queued task missing here reads as deleted.
    StoreGate gate = [this](const std::function<void(TaskStore &)> &work) {
        if (m_closing)
            throw StaleSyncSession();
        bool current = false;
        QMetaObject::invokeMethod(
            this,
            [&] {
                current = m_store->catchUp();
                if (current)
                    work(*m_store);
            },
            Qt::BlockingQueuedConnection);
        if (!current)
            throw SyncError(QStringLiteral("The data file could not be read"));
    };
    m_worker = new SyncWorker(m_options.baseUrl, m_options.tokens, m_e2eeKeys, m_options.deviceAuth, &m_session,
                              std::move(gate), m_options.clock, m_options.throttleMs);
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
    connect(m_worker, &SyncWorker::accountDeleted, this, &SyncCoordinator::onAccountDeleted);
    connect(m_worker, &SyncWorker::sessionsRevoked, this, &SyncCoordinator::onSessionsRevoked);
    connect(m_worker, &SyncWorker::e2eeStatusChanged, this, &SyncCoordinator::onE2eeStatusChanged);
    connect(m_worker, &SyncWorker::e2eeProgressChanged, this, [this](const E2eeProgress &p) {
        m_e2eeProgress = p;
        emit changed();
    });
    connect(m_worker, &SyncWorker::e2eeActionFinished, this, &SyncCoordinator::onE2eeActionFinished);
    m_thread.start();

    // A change here is sent shortly after, once the typing has stopped.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(m_options.debounceMs);
    connect(&m_debounce, &QTimer::timeout, this, [this] { request(false); });
    connect(m_store, &TaskStore::changed, this, [this] {
        count();
        if (signedIn() && autoSync() && !m_deletingAccount && !m_signingOutEverywhere && m_pending > 0)
            m_debounce.start();
        emit changed();
    });
    // With no word from the server when another device writes, the window
    // in front asks periodically while auto-sync is enabled.
    applyCadenceInterval();
    connect(&m_cadence, &QTimer::timeout, this, [this] { request(false); });

    // The stream of what other devices change. Between its ending and
    // the next try there is a wait that grows, so a server that is down is
    // not asked over and over.
    m_backoffMs = m_options.reconnectMs;
    m_realtime = new RealtimeClient(m_options.baseUrl, [this] { return m_session.token(); }, this);
    m_reconnect.setSingleShot(true);
    connect(&m_reconnect, &QTimer::timeout, this, [this] {
        if (listens())
            m_realtime->start();
    });
    m_linger.setSingleShot(true);
    m_linger.setInterval(m_options.lingerMs);
    connect(&m_linger, &QTimer::timeout, this, &SyncCoordinator::stopListening);
    connect(m_realtime, &RealtimeClient::subscribed, this, [this] {
        m_streamUp.start();
        m_syncAwaitsStream = false;
        // From here on the stream says what changes; a sync that starts
        // now brings what changed before it.
        if (m_busy)
            m_again = true;
        else
            request(false);
    });
    connect(m_realtime, &RealtimeClient::ended, this, [this](bool wasSubscribed) {
        if (!listens())
            return;
        // A stream that held is tried again soon. One that keeps ending
        // as soon as it is up waits longer each time, like one that never
        // opens: each of them brings a sync with it.
        if (wasSubscribed && m_streamUp.isValid() && m_streamUp.elapsed() >= m_options.reconnectMs * 30)
            m_backoffMs = m_options.reconnectMs;
        // The sync that waited for the stream goes without it.
        if (m_syncAwaitsStream) {
            m_syncAwaitsStream = false;
            request(false);
        }
        m_reconnect.start(m_backoffMs);
        m_backoffMs = std::min(m_backoffMs * 2, m_options.reconnectMs * 30);
    });
    connect(m_realtime, &RealtimeClient::taskEvent, this, [this](const QString &action, const QJsonObject &record) {
        const QString owner = m_session.syncOwner();
        if (owner.isEmpty() || !signedIn() || m_deletingAccount || e2eePaused())
            return;
        // A run reads and writes in steps, and this could land between
        // two of them. The run after it brings what this says, unless it
        // says nothing new: what the run itself just sent comes back as
        // an echo, and a task that is not here needs no deleting.
        if (m_busy) {
            const QString theirOwner = record.value("owner").toString();
            const bool foreign = !theirOwner.isEmpty() && theirOwner != owner;
            const bool echo = action != QLatin1String("delete")
                              && record.value("device_id").toString() == m_store->deviceId();
            const bool gone = action == QLatin1String("delete") && !m_store->task(record.value("task_id").toString());
            if (!foreign && !echo && !gone)
                m_again = true;
            return;
        }
        QJsonObject effectiveRecord = record;
        if (m_realtime->collection() == QLatin1String("encrypted_tasks") && action != QLatin1String("delete")) {
            const auto storedKey = m_e2eeKeys ? m_e2eeKeys->load(owner) : std::nullopt;
            if (!storedKey) {
                request(false);
                return;
            }
            try {
                effectiveRecord = E2eeWireMapper::decrypt(record, storedKey->dekBytes());
            } catch (...) {
                request(false);
                return;
            }
        }
        const QString changed = applyRealtimeEvent(*m_store, action, effectiveRecord, owner, m_options.clock());
        if (!changed.isEmpty())
            m_store->announceRemote({changed});
    });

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
    if (e2eeAlarm())
        return QStringLiteral("e2ee-alarm");
    if (e2eePaused())
        return QStringLiteral("locked");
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

void SyncCoordinator::refreshHistory() {
    m_history.clear();
    for (const SyncHistoryEntry &entry : m_store->history(50)) {
        m_history << QVariantMap{{QStringLiteral("timestamp"), static_cast<double>(entry.timestamp)},
                                 {QStringLiteral("status"), entry.status},
                                 {QStringLiteral("pushed"), entry.pushedCount},
                                 {QStringLiteral("pulled"), entry.pulledCount},
                                 {QStringLiteral("conflicts"), entry.conflictsResolved},
                                 {QStringLiteral("failed"), entry.failedCount},
                                 {QStringLiteral("error"), entry.errorMessage},
                                 {QStringLiteral("durationMs"), static_cast<double>(entry.durationMs)},
                                 {QStringLiteral("triggeredBy"), entry.triggeredBy}};
    }
    const SyncHistoryStats stats = m_store->historyStats();
    m_historyStats = {{QStringLiteral("totalSyncs"), stats.totalSyncs},
                      {QStringLiteral("successful"), stats.successful},
                      {QStringLiteral("pushed"), stats.pushed},
                      {QStringLiteral("pulled"), stats.pulled}};
}

void SyncCoordinator::clearHistory() {
    if (!m_store->isOpen())
        return;
    m_store->clearHistory();
    refreshHistory();
    emit historyChanged();
}

void SyncCoordinator::signIn(const QString &provider) {
    if (!m_worker || m_account != Account::None || m_signingIn || m_deletingAccount)
        return;
    m_signingIn = true;
    m_problem.clear();
    m_deletionProblem.clear();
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
    applyCadenceInterval();
    if (m_active && autoSync())
        m_cadence.start();
    if (autoSync())
        catchUp();
}

// Whether the server's stream is wanted now: signed in, auto-sync on, with
// the window in front or only just left.
bool SyncCoordinator::listens() const {
    return m_options.realtime && m_realtime && signedIn() && autoSync() && !e2eePaused()
           && (m_active || m_linger.isActive());
}

void SyncCoordinator::listen() {
    m_reconnect.stop();
    m_syncAwaitsStream = true;
    const QString wanted = (m_e2eeKnown && m_e2eeStatus.kind == E2eeStateKind::Active)
                               ? QStringLiteral("encrypted_tasks")
                               : QStringLiteral("tasks");
    m_realtime->setCollection(wanted);
    m_realtime->start();
}

void SyncCoordinator::stopListening() {
    m_reconnect.stop();
    m_linger.stop();
    m_syncAwaitsStream = false;
    m_backoffMs = m_options.reconnectMs;
    if (m_realtime)
        m_realtime->stop();
}

// A sync now. When the stream is to be opened first, the sync follows the
// stream's first word, so that nothing changes unseen between the two.
void SyncCoordinator::catchUp() {
    if (m_deletingAccount || m_signingOutEverywhere || !autoSync())
        return;
    if (listens() && !m_realtime->running() && !m_reconnect.isActive())
        listen();
    else if (!m_syncAwaitsStream)
        request(false);
}

void SyncCoordinator::networkRegained() {
    if (!signedIn() || !autoSync() || m_deletingAccount || m_signingOutEverywhere)
        return;
    m_store->requeueFailed();
    // A stream from before may be dead without knowing it.
    if (listens()) {
        m_backoffMs = m_options.reconnectMs;
        listen();
    } else {
        request(false);
    }
}

void SyncCoordinator::sleeping(bool goingToSleep) {
    if (!goingToSleep)
        networkRegained();
}

void SyncCoordinator::signOut() {
    if (!m_worker || m_deletingAccount)
        return;
    m_account = Account::None;
    m_expired = false;
    m_signingIn = false;
    m_problem.clear();
    m_deletionProblem.clear();
    m_last = {};
    m_e2eeKnown = false;
    m_e2eeStatus = {};
    m_e2eeError.clear();
    m_e2eeRecoveryKey.clear();
    m_debounce.stop();
    m_cadence.stop();
    stopListening();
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
    if (!signedIn() || m_deletingAccount)
        return;
    m_deletionProblem.clear();
    // What was given up on is tried again when the person asks.
    m_store->requeueFailed();
    count();
    request(true);
}

void SyncCoordinator::deleteAccount(bool eraseLocal) {
    if (!m_worker || !signedIn() || m_deletingAccount)
        return;
    m_deletingAccount = true;
    m_deletionProblem.clear();
    m_again = false;
    m_debounce.stop();
    m_cadence.stop();
    stopListening();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [worker = m_worker, eraseLocal] { worker->deleteAccount(eraseLocal); });
}

void SyncCoordinator::setActive(bool active) {
    if (m_active == active)
        return;
    m_active = active;
    if (!active) {
        m_cadence.stop();
        // The stream stays a while, so that moving between windows does
        // not open and close it each time.
        if (signedIn() && autoSync() && !m_deletingAccount && !m_signingOutEverywhere && m_options.realtime
            && (m_realtime->running() || m_reconnect.isActive()))
            m_linger.start();
        return;
    }
    m_linger.stop();
    if (!signedIn() || !autoSync() || m_deletingAccount || m_signingOutEverywhere)
        return;
    m_cadence.start();
    // Coming back to the window is a moment to catch up, unless that has
    // only just been done and the stream has been listening since.
    const bool stale = !m_lastAttempt.isValid() || m_lastAttempt.secsTo(m_options.clock()) >= 30;
    const bool deaf = listens() && !m_realtime->running() && !m_reconnect.isActive();
    if (stale)
        m_store->requeueFailed();
    if (stale || deaf)
        catchUp();
}

void SyncCoordinator::request(bool byUser) {
    if (!signedIn() || m_deletingAccount)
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
        refreshHistory();
        emit historyChanged();
        emit changed();
        return;
    }
    m_last = result;
    if (m_session.token().isEmpty()) {
        // The server ended the session. The tasks stay, and so do the
        // changes that wait, for the next sign-in.
        m_account = Account::None;
        m_expired = true;
        m_e2eeKnown = false;
        m_e2eeStatus = {};
        m_cadence.stop();
        stopListening();
        m_again = false;
        m_store->setSetting(QStringLiteral("sync.session"), QString());
    }
    count();
    refreshHistory();
    emit historyChanged();
    if (result.clean()) {
        m_lastSynced = m_options.clock();
        emit ranClean();
    }
    emit changed();
    if (m_again && !m_deletingAccount) {
        m_again = false;
        request(false);
    }
}

void SyncCoordinator::onAccountDeleted(DeleteAccountOutcome outcome, bool eraseLocal) {
    m_deletingAccount = false;
    switch (outcome) {
    case DeleteAccountOutcome::Deleted: {
        m_account = Account::None;
        m_expired = false;
        m_problem.clear();
        m_deletionProblem.clear();
        m_last = {};
        m_lastSynced = {};
        m_again = false;
        m_session.set(QString());
        m_store->setSetting(QStringLiteral("sync.email"), QString());
        m_store->setSetting(QStringLiteral("sync.session"), QString());
        if (eraseLocal) {
            QStringList gone;
            for (const Task &task : m_store->tasks())
                gone << task.id;
            for (const ArchivedTask &row : m_store->archived())
                gone << row.task.id;
            for (const DeletedTask &row : m_store->trashed())
                gone << row.task.id;
            if (m_store->eraseAllData())
                m_store->announceRemote(gone);
            else
                m_deletionProblem = QStringLiteral("local-incomplete");
        } else {
            m_store->clearSyncState();
        }
        count();
        refreshHistory();
        emit historyChanged();
        emit changed();
        emit accountDeleted(eraseLocal && m_deletionProblem.isEmpty());
        return;
    }
    case DeleteAccountOutcome::SessionExpired:
        m_account = Account::None;
        m_expired = true;
        m_again = false;
        m_session.set(QString());
        m_store->setSetting(QStringLiteral("sync.session"), QString());
        m_deletionProblem = QStringLiteral("expired");
        count();
        emit changed();
        return;
    case DeleteAccountOutcome::PartialAuthRejected:
        m_account = Account::None;
        m_expired = true;
        m_again = false;
        m_session.set(QString());
        m_store->setSetting(QStringLiteral("sync.session"), QString());
        m_deletionProblem = QStringLiteral("partial-auth");
        count();
        emit changed();
        return;
    case DeleteAccountOutcome::PartialRetry:
        m_account = Account::None;
        m_expired = false;
        m_again = false;
        m_session.set(QString());
        m_store->setSetting(QStringLiteral("sync.email"), QString());
        m_store->setSetting(QStringLiteral("sync.session"), QString());
        m_deletionProblem = QStringLiteral("partial-retry");
        count();
        emit changed();
        return;
    case DeleteAccountOutcome::Failed:
        m_deletionProblem = QStringLiteral("failed");
        if (m_active && autoSync())
            m_cadence.start();
        if (listens() && !m_realtime->running() && !m_reconnect.isActive())
            listen();
        emit changed();
        return;
    }
}

bool SyncCoordinator::autoSync() const {
    return m_store->setting(QStringLiteral("sync.auto"), QStringLiteral("1")) != QLatin1String("0");
}

void SyncCoordinator::setAutoSync(bool on) {
    if (autoSync() == on)
        return;
    m_store->setSetting(QStringLiteral("sync.auto"), on ? QStringLiteral("1") : QStringLiteral("0"));
    if (!on) {
        m_debounce.stop();
        m_cadence.stop();
        stopListening();
    } else if (signedIn() && !m_deletingAccount && !m_signingOutEverywhere) {
        applyCadenceInterval();
        if (m_active)
            m_cadence.start();
        catchUp();
    }
    emit changed();
}

int SyncCoordinator::syncIntervalMinutes() const {
    static const QList<int> allowed{1, 2, 5, 10, 15, 30};
    const int parsed = m_store->setting(QStringLiteral("sync.intervalMinutes"), QStringLiteral("2")).toInt();
    return allowed.contains(parsed) ? parsed : 2;
}

void SyncCoordinator::setSyncIntervalMinutes(int minutes) {
    static const QList<int> allowed{1, 2, 5, 10, 15, 30};
    if (!allowed.contains(minutes) || syncIntervalMinutes() == minutes)
        return;
    m_store->setSetting(QStringLiteral("sync.intervalMinutes"), QString::number(minutes));
    const bool running = m_cadence.isActive();
    applyCadenceInterval();
    if (running)
        m_cadence.start();
    emit changed();
}

void SyncCoordinator::applyCadenceInterval() {
    const QString stored = m_store->setting(QStringLiteral("sync.intervalMinutes"));
    if (!stored.isEmpty())
        m_cadence.setInterval(syncIntervalMinutes() * 60 * 1000);
    else
        m_cadence.setInterval(m_options.cadenceMs);
}

QVariantList SyncCoordinator::failedItems() const {
    if (!signedIn())
        return {};
    QVariantList out;
    for (const QueueItem &item : m_store->failedQueue()) {
        QString title;
        if (const auto current = m_store->task(item.taskId))
            title = current->title;
        else if (item.payload.has_value())
            title = item.payload->title;
        else
            title = tr("Deleted task");
        const QString op = item.op == QueueItem::Op::Create   ? QStringLiteral("create")
                           : item.op == QueueItem::Op::Delete ? QStringLiteral("delete")
                                                              : QStringLiteral("update");
        out << QVariantMap{{QStringLiteral("id"), item.id},
                           {QStringLiteral("taskId"), item.taskId},
                           {QStringLiteral("title"), title},
                           {QStringLiteral("operation"), op},
                           {QStringLiteral("error"), item.lastError},
                           {QStringLiteral("retries"), item.retryCount}};
    }
    return out;
}

QString SyncCoordinator::retryFailedItem(qint64 queueId) {
    if (!signedIn() || m_deletingAccount || m_signingOutEverywhere)
        return {};
    const QString outcome = m_store->recoverFailedQueueItem(queueId, true);
    count();
    emit changed();
    if (outcome == QLatin1String("queued"))
        request(true);
    return outcome;
}

QString SyncCoordinator::dismissFailedItem(qint64 queueId) {
    if (!signedIn() || m_deletingAccount || m_signingOutEverywhere)
        return {};
    const QString outcome = m_store->recoverFailedQueueItem(queueId, false);
    count();
    emit changed();
    return outcome;
}

bool SyncCoordinator::copyAuthToken() const {
    if (!signedIn())
        return false;
    const QString token = m_session.token();
    const std::optional<Jwt::Payload> payload = Jwt::decode(token);
    if (token.isEmpty() || !payload || payload->expiresAt <= m_options.clock())
        return false;
    if (QClipboard *cb = QGuiApplication::clipboard()) {
        cb->setText(token);
        return true;
    }
    return false;
}

void SyncCoordinator::signOutEverywhere() {
    if (!m_worker || !signedIn() || m_deletingAccount || m_signingOutEverywhere)
        return;
    m_signingOutEverywhere = true;
    m_deletionProblem.clear();
    m_again = false;
    m_debounce.stop();
    m_cadence.stop();
    stopListening();
    emit changed();
    QMetaObject::invokeMethod(m_worker, &SyncWorker::revokeSessions);
}

void SyncCoordinator::onSessionsRevoked(SignOutEverywhereOutcome outcome) {
    m_signingOutEverywhere = false;
    if (outcome == SignOutEverywhereOutcome::Failed) {
        if (m_active && autoSync())
            m_cadence.start();
        if (listens() && !m_realtime->running() && !m_reconnect.isActive())
            listen();
        emit changed();
        emit everywhereSignOutFinished(false, false);
        return;
    }
    m_account = Account::None;
    m_expired = false;
    m_signingIn = false;
    m_problem.clear();
    m_deletionProblem.clear();
    m_last = {};
    m_e2eeKnown = false;
    m_e2eeStatus = {};
    m_e2eeError.clear();
    m_e2eeRecoveryKey.clear();
    m_session.set(QString());
    m_store->setSetting(QStringLiteral("sync.email"), QString());
    m_store->setSetting(QStringLiteral("sync.session"), QString());
    emit changed();
    emit everywhereSignOutFinished(true, outcome == SignOutEverywhereOutcome::AllEnded);
}

void SyncCoordinator::onE2eeStatusChanged(const E2eeStatus &status) {
    const bool wasPaused = e2eePaused();
    const bool wasActive = m_e2eeKnown && m_e2eeStatus.kind == E2eeStateKind::Active;
    m_e2eeStatus = status;
    m_e2eeKnown = true;
    const bool nowPaused = e2eePaused();
    const bool nowActive = status.kind == E2eeStateKind::Active;

    if (nowPaused) {
        stopListening();
    } else if (wasPaused || wasActive != nowActive) {
        if (m_realtime && m_realtime->running())
            stopListening();
        if (listens())
            listen();
    }
    emit changed();
}

void SyncCoordinator::onE2eeActionFinished(bool ok, const QString &error, const QString &recoveryKey,
                                           const QString &exportedMcpJson, bool triggerSync) {
    m_e2eeBusy = false;
    m_e2eeProgress = {};
    m_e2eeError = ok ? QString() : error;
    if (!recoveryKey.isEmpty())
        m_e2eeRecoveryKey = recoveryKey;
    if (!exportedMcpJson.isEmpty()) {
        if (QClipboard *cb = QGuiApplication::clipboard())
            cb->setText(exportedMcpJson);
        emit e2eeNotice(tr("MCP encryption key copied to the clipboard."));
    }
    emit changed();
    if (ok && triggerSync && signedIn()) {
        m_store->requeueFailed();
        count();
        request(true);
    }
}

void SyncCoordinator::e2eeEnable(const QString &passphrase) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    m_e2eeProgress = {};
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, passphrase] { w->e2eeEnable(passphrase); });
}

void SyncCoordinator::e2eeUnlock(const QString &passphrase, const QString &recoveryKey) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, passphrase, recoveryKey] {
        w->e2eeUnlock(passphrase, recoveryKey);
    });
}

void SyncCoordinator::e2eeResumeMigration(const QString &passphrase, const QString &recoveryKey) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    m_e2eeProgress = {};
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, passphrase, recoveryKey] {
        w->e2eeResumeMigration(passphrase, recoveryKey);
    });
}

void SyncCoordinator::e2eeAbortMigration() {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, &SyncWorker::e2eeAbortMigration);
}

void SyncCoordinator::e2eeChangePassphrase(const QString &currentPassphrase, const QString &newPassphrase) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, currentPassphrase, newPassphrase] {
        w->e2eeChangePassphrase(currentPassphrase, newPassphrase);
    });
}

void SyncCoordinator::e2eeResetPassphraseOnDevice(const QString &newPassphrase) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, newPassphrase] {
        w->e2eeResetPassphraseOnDevice(newPassphrase);
    });
}

void SyncCoordinator::e2eeRegenerateRecoveryKey() {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, &SyncWorker::e2eeRegenerateRecoveryKey);
}

void SyncCoordinator::e2eeCopyMcpKey() {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, &SyncWorker::e2eeExportMcpKey);
}

void SyncCoordinator::e2eeRotateDek(const QString &newPassphrase, bool revokeOtherSessions) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    m_e2eeProgress = {};
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, newPassphrase, revokeOtherSessions] {
        w->e2eeRotateDek(newPassphrase, revokeOtherSessions);
    });
}

void SyncCoordinator::e2eeAbortRotation() {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, &SyncWorker::e2eeAbortRotation);
}

void SyncCoordinator::e2eeResetVault(const QString &newPassphrase) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, newPassphrase] {
        w->e2eeResetVault(newPassphrase);
    });
}

void SyncCoordinator::e2eeAcknowledgeVaultChanged(const QString &passphrase, const QString &recoveryKey) {
    if (!m_worker || !signedIn() || m_e2eeBusy)
        return;
    m_e2eeBusy = true;
    m_e2eeError.clear();
    emit changed();
    QMetaObject::invokeMethod(m_worker, [w = m_worker, passphrase, recoveryKey] {
        w->e2eeAcknowledgeVaultChanged(passphrase, recoveryKey);
    });
}

void SyncCoordinator::e2eeDismissRecoveryKey() {
    if (m_e2eeRecoveryKey.isEmpty())
        return;
    m_e2eeRecoveryKey.clear();
    emit changed();
}

void SyncCoordinator::e2eeCopyRecoveryKey() const {
    if (m_e2eeRecoveryKey.isEmpty())
        return;
    if (QClipboard *cb = QGuiApplication::clipboard())
        cb->setText(m_e2eeRecoveryKey);
}
