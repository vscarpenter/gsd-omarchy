#include <QClipboard>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusServer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QMutex>
#include <QRegularExpression>
#include <QSemaphore>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>
#include <QtTest>
#include <atomic>

#include "accountdeleter.h"
#include "analytics.h"
#include "applink.h"
#include "backend.h"
#include "background.h"
#include "backup.h"
#include "captureparser.h"
#include "cli.h"
#include "duedate.h"
#include "desktopnotifier.h"
#include "escalation.h"
#include "filepicker.h"
#include "notifier.h"
#include "pocketbase.h"
#include "realtime.h"
#include "recurrence.h"
#include "reminder.h"
#include "reminders.h"
#include "shelfmodel.h"
#include "syncauth.h"
#include "topthree.h"
#include "weeklysweep.h"
#include "synccoordinator.h"
#include "syncengine.h"
#include "syncports.h"
#include "systemdwaketimer.h"
#include "task.h"
#include "tasklistmodel.h"
#include "timetracking.h"
#include "taskstore.h"
#include "theme.h"
#include "tokenstore.h"
#include "e2eecrypto.h"
#include "e2eekeystore.h"
#include "e2eevault.h"
#include "translator.h"
#include "waketimer.h"
#include "wire.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// Types text into whatever has the keyboard; QTest::keyClicks is for widgets.
void type(QWindow *window, const QString &text) {
    for (const QChar c : text)
        QTest::keyClick(window, c.toLatin1());
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

const QDateTime importTime = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);

// A task as a backup row, with whatever else the row should carry.
QJsonObject row(const QString &id, const QString &title, const QJsonObject &extra = {}) {
    QJsonObject json{{"id", id}, {"title", title}, {"urgent", false}, {"important", false},
                     {"createdAt", "2026-08-01T09:00:00.000Z"}, {"updatedAt", "2026-08-01T09:00:00.000Z"}};
    for (auto it = extra.begin(); it != extra.end(); ++it)
        json[it.key()] = it.value();
    return json;
}

BackupImport backupOf(const QJsonObject &root) {
    return BackupFile::read(QJsonDocument(root).toJson(), importTime);
}

Task taskOf(const QString &id, const QString &title) {
    return *Task::fromJson(row(id, title));
}

QStringList titlesOf(const QList<Task> &tasks) {
    QStringList titles;
    for (const Task &task : tasks)
        titles << task.title;
    titles.sort();
    return titles;
}

// Saves a task as the editor would, with some of what it loaded changed.
QString saveWith(Backend &backend, const QString &id, const QVariantMap &changes) {
    QVariantMap draft = backend.task(id);
    for (auto change = changes.cbegin(); change != changes.cend(); ++change)
        draft.insert(change.key(), change.value());
    return backend.save(id, draft);
}

// With GSD_LOOK_DIR set, saves what the window shows at this point of a
// test, for looking at a state that only typing reaches.
void snap(QQuickWindow *window, const QString &name) {
    const QString dir = qEnvironmentVariable("GSD_LOOK_DIR");
    if (dir.isEmpty())
        return;
    // Long enough for a label that floats or a button that fades in to settle.
    QTest::qWait(400);
    window->grabWindow().save(dir + QLatin1Char('/') + name + QStringLiteral(".png"));
}

// A file picker that answers at once with the file a test chose, as the
// user would have, or says nothing, as when the dialog is dismissed.
class AnsweringPicker : public FilePicker {
public:
    void openBackup() override {
        ++asked;
        if (answer.isValid())
            emit openSelected(answer);
    }
    void saveBackup(const QUrl &suggestedUrl) override {
        ++asked;
        suggested = suggestedUrl;
        if (answer.isValid())
            emit saveSelected(answer);
    }
    QUrl answer;
    QUrl suggested;
    int asked = 0;
};

// A notifier that keeps what it was asked to show, and presses a reminder's
// buttons when a test says so.
class RecordingNotifier : public Notifier {
public:
    struct Shown {
        QString taskId;
        QString title;
        QString body;
        QStringList actions;
    };
    void show(const QString &taskId, const QString &title, const QString &body, const QList<Action> &actions) override {
        QStringList keys;
        for (const Action &action : actions)
            keys << action.key;
        shown << Shown{taskId, title, body, keys};
    }
    void withdraw(const QString &taskId) override { withdrawn << taskId; }
    QList<Shown> shown;
    QStringList withdrawn;
};

// A wake timer that keeps what it was asked, and does nothing.
class RecordingWakeTimer : public WakeTimer {
public:
    // Like the real one, it says it is idle as soon as it has nothing to do.
    void setEnabled(bool on) override {
        enabled << on;
        emit idle();
    }
    void arm(const QDateTime &when) override { armed << when; }
    bool busy() const override { return false; }
    QList<bool> enabled;
    QList<QDateTime> armed;
};

// The app with the window, as the reminders that run without it see it.
class RecordingAppLink : public AppLink {
public:
    bool running() const override { return up; }
    void send(const QString &taskId, const QString &action) override { sent << QStringList{taskId, action}; }
    void open(const QString &taskId) override { opened << taskId; }
    bool up = false;
    QList<QStringList> sent;
    QStringList opened;
};

// The desktop's notification service as a test sees it: the same methods
// and signals, on a connection of the test's own.
class StandInNotifications : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")

public:
    QList<QVariantList> notified;
    QList<uint> closed;

public slots:
    uint Notify(const QString &app, uint replaces, const QString &icon, const QString &summary, const QString &body,
                const QStringList &actions, const QVariantMap &hints, int timeout) {
        notified << QVariantList{app, replaces, icon, summary, body, actions, hints, timeout};
        return replaces != 0 ? replaces : 40 + static_cast<uint>(notified.size());
    }
    void CloseNotification(uint id) { closed << id; }

signals:
    void ActionInvoked(uint id, const QString &action);
    void NotificationClosed(uint id, uint reason);
    void ActivationToken(uint id, const QString &token);
};

// The app's own English for as long as it lives: counted strings take their
// singular from the catalog, so a test that reads one needs it installed.
// The language file is a temp one, never the desktop's.
// A server kept in memory, behaving as the real one does where the sync
// depends on it: listing by when a record was last written, the guarded
// writes that compare versions, and a refused token that lists as empty.
class FakeServer : public SyncRemote {
public:
    QList<QJsonObject> records;
    QString owner = "user1";
    bool guest = false;
    bool rateLimited = false;
    QStringList failTaskIds;
    QStringList conflictTaskIds;
    QStringList calls;
    bool accountRouteDeployed = false;
    bool sessionsRouteDeployed = true;
    int sessionsFailureStatus = 0;
    int routeFailureStatus = 0;
    int failDeleteTaskDirectAfter = -1;
    int deleteDirectCalls = 0;
    bool failDeleteUserRecord = false;
    bool accountDeletedOnServer = false;
    std::function<void()> onList;
    QDateTime serverClock = QDateTime::fromString("2026-12-24T11:00:00.000Z", Qt::ISODateWithMs);
    int nextRecord = 1;

    QString tick() {
        serverClock = serverClock.addSecs(1);
        return PbDates::formatSpace(serverClock);
    }
    QJsonObject *find(const QString &taskId) {
        for (QJsonObject &record : records)
            if (record.value("task_id").toString() == taskId)
                return &record;
        return nullptr;
    }
    // A record as another device wrote it.
    void put(const Task &task, const QString &device = "phone") {
        QJsonObject record = WireMapper::push(task, device, owner, 15);
        record["updated"] = tick();
        if (QJsonObject *existing = find(task.id)) {
            record["id"] = existing->value("id");
            *existing = record;
        } else {
            record["id"] = QString("rec%1").arg(nextRecord++);
            records << record;
        }
    }
    TaskListPage listTasks(int page, const QString &cursor) override {
        calls << "list";
        if (onList)
            onList();
        QList<QJsonObject> matching;
        if (!guest)
            for (const QJsonObject &record : records)
                if (record.value("updated").toString() >= cursor)
                    matching << record;
        std::sort(matching.begin(), matching.end(), [](const QJsonObject &a, const QJsonObject &b) {
            return a.value("updated").toString() != b.value("updated").toString()
                       ? a.value("updated").toString() < b.value("updated").toString()
                       : a.value("id").toString() < b.value("id").toString();
        });
        TaskListPage result;
        result.page = page;
        result.totalItems = static_cast<int>(matching.size());
        result.totalPages = std::max(1, (result.totalItems + 199) / 200);
        // A record with no task id does not decode, and is still counted.
        for (const QJsonObject &record : matching.mid((page - 1) * 200, 200))
            if (record.value("task_id").isString())
                result.items << record;
        return result;
    }
    void write(const QString &what, const QString &taskId) {
        calls << what + " " + taskId;
        if (rateLimited)
            throw RateLimited();
        if (guest)
            throw Unauthorized(401);
        if (conflictTaskIds.contains(taskId))
            throw VersionConflict();
        if (failTaskIds.contains(taskId))
            throw HttpError(500, "the server is unwell");
    }
    QJsonObject createTask(const QJsonObject &wire) override {
        write("create", wire.value("task_id").toString());
        QJsonObject record = wire;
        record["id"] = QString("rec%1").arg(nextRecord++);
        record["updated"] = tick();
        records << record;
        return record;
    }
    void updateTaskGuarded(const QString &recordId, const QString &expectedVersion, const QJsonObject &wire) override {
        write("update", wire.value("task_id").toString());
        for (QJsonObject &record : records) {
            if (record.value("id").toString() != recordId)
                continue;
            if (record.value("client_updated_at").toString() != expectedVersion)
                throw VersionConflict();
            if (wire.value("client_updated_at").toString() == expectedVersion)
                throw HttpError(400, "the version did not change");
            QJsonObject next = wire;
            next["id"] = recordId;
            next["updated"] = tick();
            record = next;
            return;
        }
        throw HttpError(404, "no such record");
    }
    void deleteTaskGuarded(const QString &recordId, const QString &expectedVersion) override {
        for (qsizetype i = 0; i < records.size(); ++i) {
            if (records[i].value("id").toString() != recordId)
                continue;
            write("delete", records[i].value("task_id").toString());
            if (records[i].value("client_updated_at").toString() != expectedVersion)
                throw VersionConflict();
            records.removeAt(i);
            return;
        }
        throw HttpError(404, "no such record");
    }
    void confirmIdentity(const QString &ownerId) override {
        calls << "identity";
        if (guest)
            throw Unauthorized(401);
        if (owner != ownerId)
            throw IdentityMismatch();
    }
    void deleteAccountViaRoute() override {
        calls << "deleteAccountRoute";
        if (guest)
            throw Unauthorized(401);
        if (!accountRouteDeployed)
            throw HttpError(404, "not found");
        if (routeFailureStatus > 0) {
            if (routeFailureStatus == 401 || routeFailureStatus == 403)
                throw Unauthorized(routeFailureStatus);
            throw HttpError(routeFailureStatus, "route error");
        }
        records.clear();
        accountDeletedOnServer = true;
    }
    void deleteTaskDirect(const QString &recordId) override {
        calls << "deleteDirect " + recordId;
        if (guest)
            throw Unauthorized(401);
        if (failDeleteTaskDirectAfter >= 0 && deleteDirectCalls >= failDeleteTaskDirectAfter)
            throw HttpError(500, "delete failed");
        ++deleteDirectCalls;
        for (qsizetype i = 0; i < records.size(); ++i) {
            if (records[i].value("id").toString() == recordId) {
                records.removeAt(i);
                return;
            }
        }
    }
    void deleteUserRecord(const QString &userId) override {
        calls << "deleteUser " + userId;
        if (guest)
            throw Unauthorized(401);
        if (owner != userId)
            throw Unauthorized(403);
        if (failDeleteUserRecord)
            throw HttpError(500, "user delete failed");
        accountDeletedOnServer = true;
    }
    void revokeAllSessions() override {
        calls << "revokeSessions";
        if (guest)
            throw Unauthorized(401);
        if (!sessionsRouteDeployed)
            throw HttpError(404, "not found");
        if (sessionsFailureStatus > 0) {
            if (sessionsFailureStatus == 401 || sessionsFailureStatus == 403)
                throw Unauthorized(sessionsFailureStatus);
            throw HttpError(sessionsFailureStatus, "sessions route error");
        }
    }
};

// A store, a server and an engine between them, on one clock that moves
// only when a test moves it.
struct SyncBench {
    QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
    TaskStore store{":memory:", [this] { return clock; }};
    FakeServer server;
    QString owner = "user1";
    SyncEngine engine{server, [this](const std::function<void(TaskStore &)> &work) { work(store); },
                      [this] { return clock; }, [this] { return owner; }, 0};

    Task add(const QString &title) {
        Task draft;
        draft.title = title;
        return *store.add(draft);
    }
    // A task another device made an hour ago.
    Task remote(const QString &id, const QString &title) {
        Task task;
        task.id = id;
        task.title = title;
        task.createdAt = task.updatedAt = clock.addSecs(-3600);
        server.put(task);
        return task;
    }
    void wait(int seconds) { clock = clock.addSecs(seconds); }
};

// A token shaped as the server's are: three parts, the middle one saying
// whose it is and when it ends. The last part tells two tokens apart.
QString makeJwt(const QString &userId, const QDateTime &expires, const QString &mark = "sig") {
    auto part = [](const QJsonObject &object) {
        return QString::fromLatin1(QJsonDocument(object).toJson(QJsonDocument::Compact)
                                       .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    };
    return part({{"alg", "HS256"}}) + "." + part({{"id", userId}, {"exp", expires.toSecsSinceEpoch()}, {"type", "auth"}}) + "."
           + mark;
}

struct StubRequest {
    QByteArray verb;
    QString path;
    QUrlQuery query;
    QByteArray authorization;
    QByteArray contentType;
    QByteArray body;
    QJsonObject json() const { return QJsonDocument::fromJson(body).object(); }
};

struct StubResponse {
    int status = 200;
    QByteArray body = "{}";
};

// An HTTP server on this machine alone, on a thread of its own, since the
// client under test blocks the thread that calls it. No request of a test
// leaves the machine.
class StubServer : public QThread {
public:
    using Handler = std::function<StubResponse(const StubRequest &)>;

    explicit StubServer(Handler handler) : m_handler(std::move(handler)) {
        start();
        m_ready.acquire();
    }
    ~StubServer() override {
        quit();
        wait();
    }
    QString url() const { return QString("http://127.0.0.1:%1").arg(m_port); }
    // With this set, a GET of /api/realtime is answered with a stream that
    // stays open: the server's first word, naming the stream, and then
    // whatever a test pushes down it.
    std::atomic<bool> streaming{false};
    int streams() const { return m_streamsOpen; }
    int opened() const { return m_streamsOpened; }
    void push(const QByteArray &frames) {
        QMetaObject::invokeMethod(m_context, [this, frames] {
            for (QTcpSocket *stream : std::as_const(m_streams)) {
                stream->write(frames);
                stream->flush();
            }
        }, Qt::BlockingQueuedConnection);
    }
    void dropStreams() {
        QMetaObject::invokeMethod(m_context, [this] {
            for (QTcpSocket *stream : QList<QTcpSocket *>(m_streams))
                stream->disconnectFromHost();
        }, Qt::BlockingQueuedConnection);
    }
    QList<StubRequest> requests() {
        QMutexLocker lock(&m_mutex);
        return m_requests;
    }
    void forget() {
        QMutexLocker lock(&m_mutex);
        m_requests.clear();
    }

protected:
    void run() override {
        QTcpServer server;
        QObject context;
        m_context = &context;
        server.listen(QHostAddress::LocalHost, 0);
        m_port = server.serverPort();
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
            while (QTcpSocket *socket = server.nextPendingConnection()) {
                auto buffer = std::make_shared<QByteArray>();
                auto answered = std::make_shared<bool>(false);
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer, answered] {
                    buffer->append(socket->readAll());
                    const qsizetype head = buffer->indexOf("\r\n\r\n");
                    if (head < 0 || *answered)
                        return;
                    const QList<QByteArray> lines = buffer->left(head).split('\n');
                    StubRequest request;
                    qsizetype length = 0;
                    for (qsizetype i = 1; i < lines.size(); ++i) {
                        const qsizetype colon = lines[i].indexOf(':');
                        const QByteArray name = lines[i].left(colon).trimmed().toLower();
                        const QByteArray value = lines[i].mid(colon + 1).trimmed();
                        if (name == "content-length")
                            length = value.toLongLong();
                        else if (name == "authorization")
                            request.authorization = value;
                        else if (name == "content-type")
                            request.contentType = value;
                    }
                    if (buffer->size() < head + 4 + length)
                        return;
                    *answered = true;
                    const QList<QByteArray> first = lines[0].trimmed().split(' ');
                    request.verb = first.value(0);
                    const QUrl target = QUrl::fromEncoded(first.value(1));
                    request.path = target.path();
                    request.query = QUrlQuery(target);
                    request.body = buffer->mid(head + 4, length);
                    {
                        QMutexLocker lock(&m_mutex);
                        m_requests << request;
                    }
                    if (streaming && request.verb == "GET" && request.path == "/api/realtime") {
                        const QByteArray name = "stream-" + QByteArray::number(++m_streamsOpened);
                        socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n\r\n"
                                      "id:" + name + "\nevent:PB_CONNECT\ndata:{\"clientId\":\"" + name + "\"}\n\n");
                        socket->flush();
                        m_streams << socket;
                        ++m_streamsOpen;
                        QObject::connect(socket, &QTcpSocket::disconnected, socket, [this, socket] {
                            m_streams.removeAll(socket);
                            --m_streamsOpen;
                        });
                        return;
                    }
                    const StubResponse response = m_handler(request);
                    socket->write("HTTP/1.1 " + QByteArray::number(response.status) + " Stub\r\nContent-Type: application/json\r\n"
                                  "Content-Length: " + QByteArray::number(response.body.size()) + "\r\nConnection: close\r\n\r\n"
                                  + response.body);
                    socket->disconnectFromHost();
                });
            }
        });
        m_ready.release();
        exec();
    }

private:
    Handler m_handler;
    QSemaphore m_ready;
    quint16 m_port = 0;
    QMutex m_mutex;
    QList<StubRequest> m_requests;
    // The server thread's own, but for the two counts.
    QObject *m_context = nullptr;
    QList<QTcpSocket *> m_streams;
    std::atomic<int> m_streamsOpen{0};
    std::atomic<int> m_streamsOpened{0};
};

// The stand-in server behind real HTTP: the routes the sync and the
// sign-in use, answering as the GSD server does.
struct PocketBaseStub {
    QMutex mutex;
    FakeServer server;
    QStringList accepted; // the tokens it takes for the owner's
    QString email = "someone@example.com";
    QString state = "state-1";
    QDateTime now = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
    int issued = 0;
    int refreshes = 0;
    int holdMs = 0; // how long each answer is kept back
    bool refuseSubscriptions = false;

    QString issue() {
        const QString token = makeJwt(server.owner, now.addDays(14), QString("issue%1").arg(++issued));
        accepted << token;
        return token;
    }
    QByteArray auth(const QString &token) {
        return QJsonDocument(QJsonObject{{"token", token}, {"record", QJsonObject{{"id", server.owner}, {"email", email}}}})
            .toJson(QJsonDocument::Compact);
    }
    StubResponse handle(const StubRequest &request) {
        if (holdMs > 0)
            QThread::msleep(static_cast<unsigned long>(holdMs));
        QMutexLocker lock(&mutex);
        const bool known = accepted.contains(QString::fromUtf8(request.authorization));
        server.guest = !known;
        try {
            if (request.path == "/api/collections/users/auth-methods")
                return {200, QJsonDocument(QJsonObject{{"oauth2", QJsonObject{{"providers", QJsonArray{QJsonObject{
                    {"name", "google"}, {"displayName", "Google"}, {"state", state},
                    {"authURL", "https://accounts.example/o/auth?client_id=abc&state=" + state + "&redirect_uri="},
                    {"codeVerifier", "verifier-1"}, {"codeChallenge", "challenge-1"}, {"codeChallengeMethod", "S256"}}}}}}})
                                 .toJson(QJsonDocument::Compact)};
            if (request.path == "/api/collections/users/auth-with-oauth2") {
                const QJsonObject body = request.json();
                if (body.value("provider") != "google" || body.value("code") != "good-code"
                    || body.value("codeVerifier") != "verifier-1"
                    || body.value("redirectURL") != "https://api.vinny.io/ios-oauth-redirect/")
                    return {400, "{\"message\":\"Failed to authenticate.\"}"};
                return {200, auth(issue())};
            }
            if (request.path == "/api/realtime" && request.verb == "POST")
                return refuseSubscriptions ? StubResponse{403, "{}"} : StubResponse{204, ""};
            if (request.path == "/api/collections/users/auth-refresh") {
                if (!known)
                    return {401, "{}"};
                ++refreshes;
                return {200, auth(issue())};
            }
            if (request.path == "/api/collections/tasks/records" && request.verb == "GET") {
                const QString filter = request.query.queryItemValue("filter", QUrl::FullyDecoded);
                const TaskListPage page = server.listTasks(request.query.queryItemValue("page").toInt(), filter.section('"', 1, 1));
                QJsonArray items;
                for (const QJsonObject &item : page.items)
                    items << item;
                return {200, QJsonDocument(QJsonObject{{"page", page.page}, {"perPage", 200}, {"totalPages", page.totalPages},
                                                       {"totalItems", page.totalItems}, {"items", items}})
                                 .toJson(QJsonDocument::Compact)};
            }
            if (request.path == "/api/collections/tasks/records" && request.verb == "POST")
                return {200, QJsonDocument(server.createTask(request.json())).toJson(QJsonDocument::Compact)};
            if (request.path.startsWith("/api/collections/tasks/records/") && request.verb == "DELETE") {
                const QString recordId = QUrl::fromPercentEncoding(request.path.section('/', -1).toUtf8());
                server.deleteTaskDirect(recordId);
                return {204, ""};
            }
            if (request.path == "/api/gsd/account" && request.verb == "DELETE") {
                server.deleteAccountViaRoute();
                if (server.accountDeletedOnServer)
                    accepted.clear();
                return {204, ""};
            }
            if (request.path == "/api/gsd/sessions" && request.verb == "DELETE") {
                server.revokeAllSessions();
                accepted.clear();
                return {204, ""};
            }
            if (request.path.startsWith("/api/collections/users/records/") && request.verb == "DELETE") {
                const QString userId = QUrl::fromPercentEncoding(request.path.section('/', -1).toUtf8());
                server.deleteUserRecord(userId);
                if (server.accountDeletedOnServer)
                    accepted.clear();
                return {204, ""};
            }
            if (request.path.startsWith("/api/gsd/tasks/")) {
                const QString recordId = request.path.section('/', -1);
                const QString expected = request.json().value("expected_version").toString();
                if (request.verb == "PATCH")
                    server.updateTaskGuarded(recordId, expected, request.json().value("data").toObject());
                else if (request.verb == "DELETE")
                    server.deleteTaskGuarded(recordId, expected);
                else
                    return {405, "{}"};
                return {200, "{}"};
            }
        } catch (const RateLimited &) {
            return {429, "{}"};
        } catch (const VersionConflict &) {
            return {412, "{}"};
        } catch (const Unauthorized &refused) {
            return {refused.code, "{}"};
        } catch (const HttpError &failure) {
            return {failure.code, "{}"};
        }
        return {404, "{}"};
    }
    StubServer::Handler handler() {
        return [this](const StubRequest &request) { return handle(request); };
    }
};

// The sync as the app sets it up, against a stub server: a store, the
// sign-in kept in memory, and a browser that only notes where it was sent.
struct SyncDesk {
    QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
    TaskStore store;
    MemoryTokenStore tokens;
    QList<QUrl> opened;
    int cleanRuns = 0;
    PocketBaseStub *server = nullptr;
    std::unique_ptr<SyncCoordinator> sync;

    // With `realtime` the coordinator listens to the server's stream too,
    // and asks by itself only rarely, so a test can tell the two apart.
    // A `file` is one that another run of the app can write to as well.
    explicit SyncDesk(const QString &url, bool realtime = false, int cadenceMs = 60, const QString &file = ":memory:")
        : store(file, [this] { return clock = clock.addMSecs(1); }) {
        SyncCoordinator::Options options;
        options.baseUrl = url;
        options.tokens = &tokens;
        options.clock = [this] { return clock; };
        options.openBrowser = [this](const QUrl &page) {
            opened << page;
            return true;
        };
        options.debounceMs = 20;
        options.cadenceMs = cadenceMs;
        options.throttleMs = 0;
        options.realtime = realtime;
        options.reconnectMs = 20;
        options.lingerMs = 150;
        sync = std::make_unique<SyncCoordinator>(&store, options);
        QObject::connect(sync.get(), &SyncCoordinator::ranClean, sync.get(), [this] { ++cleanRuns; });
    }
};

struct English {
    QTemporaryDir dir;
    Translator translator{dir.path() + "/language"};
    English() { QCoreApplication::installTranslator(&translator); }
    ~English() { QCoreApplication::removeTranslator(&translator); }
};

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class GSDTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void captureFilesTheTaskByItsShorthand() {
        TaskStore store(":memory:");
        Backend backend(&store);
        QCOMPARE(backend.capture("Ship the deck !! #Work https://example.com/deck."), QString());
        QCOMPARE(backend.capture("Plan the offsite *"), QString());
        QCOMPARE(backend.capture("Answer the survey !"), QString());
        QCOMPARE(backend.capture("Sort the bookmarks"), QString());

        const QList<QObject *> lists = backend.quadrants();
        QStringList titles;
        for (QObject *list : lists) {
            const auto *model = qobject_cast<TaskListModel *>(list);
            QCOMPARE(model->count(), 1);
            QCOMPARE(model->activeCount(), 1);
            titles << model->tasks().first().title;
        }
        QCOMPARE(titles, QStringList({"Ship the deck", "Plan the offsite", "Answer the survey", "Sort the bookmarks"}));
        const Task first = qobject_cast<TaskListModel *>(lists[0])->tasks().first();
        QCOMPARE(first.tags, QStringList{"work"});
        QCOMPARE(first.description, QString("https://example.com/deck"));
        QCOMPARE(backend.taskCount(), 4);

        // Nothing to add, and too much to add, are said and not saved.
        QVERIFY(!backend.capture("  !! #tag ").isEmpty());
        QVERIFY(!backend.capture(QString(81, 'x')).isEmpty());
        QCOMPARE(backend.taskCount(), 4);

        const QVariantMap preview = backend.preview("Call the bank ! #money");
        QCOMPARE(preview.value("quadrant").toInt(), 2);
        QCOMPARE(preview.value("title").toString(), QString("Call the bank"));
        QCOMPARE(preview.value("tags").toStringList(), QStringList{"money"});
    }

    void listsKeepWhatIsDoneBelowWhatIsNot() {
        QDateTime clock = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        Backend backend(&store);
        for (const QString title : {"One", "Two", "Three"})
            QCOMPARE(backend.capture(title), QString());
        auto *list = qobject_cast<TaskListModel *>(backend.quadrants()[3]);
        auto titles = [&] {
            QStringList found;
            for (const Task &task : list->tasks())
                found << task.title;
            return found;
        };
        // Newest on top.
        QCOMPARE(titles(), QStringList({"Three", "Two", "One"}));

        backend.toggleCompleted(list->tasks()[0].id);
        QCOMPARE(titles(), QStringList({"Two", "One", "Three"}));
        QCOMPARE(list->activeCount(), 2);

        backend.setShowCompleted(false);
        QCOMPARE(titles(), QStringList({"Two", "One"}));
        QCOMPARE(store.setting("showCompleted"), QString("0"));
        // The choice outlasts the window.
        Backend again(&store);
        QVERIFY(!again.showCompleted());
    }

    void everyStepCanBeTakenBackAndRedone() {
        TaskStore store(":memory:");
        Backend backend(&store);
        QVERIFY(!backend.canUndo());
        QCOMPARE(backend.capture("Write the report *"), QString());
        const QString id = backend.selectedId();
        QVERIFY(!id.isEmpty());

        backend.moveToQuadrant(id, 0);
        backend.toggleCompleted(id);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        backend.remove(id);
        QCOMPARE(notices.size(), 1);
        QVERIFY(notices.first().contains("Write the report"));
        QCOMPARE(backend.taskCount(), 0);
        QCOMPARE(backend.selectedId(), QString());

        backend.undo(); // the delete
        QCOMPARE(backend.taskCount(), 1);
        QCOMPARE(backend.selectedId(), id);
        QVERIFY(store.task(id)->completed);
        backend.undo(); // the completion
        QVERIFY(!store.task(id)->completed);
        QVERIFY(!store.task(id)->completedAt.isValid());
        backend.undo(); // the move
        QCOMPARE(store.task(id)->quadrant(), Quadrant::Schedule);
        backend.undo(); // the capture
        QCOMPARE(backend.taskCount(), 0);
        QVERIFY(!backend.canUndo());

        backend.redo();
        backend.redo();
        QCOMPARE(store.task(id)->quadrant(), Quadrant::DoFirst);
        QVERIFY(backend.canRedo());
        // A new step ends what could be redone.
        backend.moveToQuadrant(id, 3);
        QVERIFY(!backend.canRedo());
        QCOMPARE(store.task(id)->quadrant(), Quadrant::Eliminate);
    }

    void arrowsWalkTheMatrix() {
        QDateTime clock = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        Backend backend(&store);
        // Do First: A2, A1. Schedule: B1. Delegate: none. Eliminate: D1.
        for (const QString text : {"A1 !!", "A2 !!", "B1 *", "D1"})
            QCOMPARE(backend.capture(text), QString());
        auto selected = [&] { return store.task(backend.selectedId())->title; };

        backend.select(QString());
        backend.moveSelection(0, 1);
        QCOMPARE(selected(), QString("A2"));
        backend.moveSelection(0, 1);
        QCOMPARE(selected(), QString("A1"));
        // Delegate, below, is empty: there is nowhere to go.
        backend.moveSelection(0, 1);
        QCOMPARE(selected(), QString("A1"));
        backend.moveSelection(1, 0);
        QCOMPARE(selected(), QString("B1"));
        backend.moveSelection(1, 0);
        QCOMPARE(selected(), QString("B1"));
        backend.moveSelection(0, 1);
        QCOMPARE(selected(), QString("D1"));
        backend.moveSelection(-1, 0);
        QCOMPARE(selected(), QString("D1"));
        backend.moveSelection(0, -1);
        QCOMPARE(selected(), QString("B1"));
        backend.moveSelection(-1, 0);
        QCOMPARE(selected(), QString("A2"));

        // Deleting the selected task lands on its neighbor.
        backend.remove(backend.selectedId());
        QCOMPARE(selected(), QString("A1"));
    }

    void editorSavesWhatItIsGiven() {
        TaskStore store(":memory:");
        Backend backend(&store);
        QCOMPARE(backend.capture("Draft"), QString());
        const QString id = backend.selectedId();
        const QVariantMap loaded = backend.task(id);
        QCOMPARE(loaded.value("title").toString(), QString("Draft"));
        QVERIFY(backend.task("nope").isEmpty());

        QCOMPARE(saveWith(backend, id, {{"title", "  Final draft "}, {"note", "Two pages"}, {"urgent", true},
                                        {"important", true}, {"tags", "#Work, home  work"}}),
                 QString());
        const Task saved = *store.task(id);
        QCOMPARE(saved.title, QString("Final draft"));
        QCOMPARE(saved.description, QString("Two pages"));
        QCOMPARE(saved.quadrant(), Quadrant::DoFirst);
        QCOMPARE(saved.tags, QStringList({"work", "home"}));
        QCOMPARE(backend.task(id).value("tags").toString(), QString("work, home"));

        QVERIFY(!saveWith(backend, id, {{"title", ""}}).isEmpty());
        QVERIFY(!saveWith(backend, id, {{"title", QString(81, 'x')}}).isEmpty());
        QVERIFY(!saveWith(backend, id, {{"note", QString(601, 'x')}}).isEmpty());
        QVERIFY(!saveWith(backend, id, {{"tags", QString(31, 't')}}).isEmpty());
        QVERIFY(!backend.save("nope", backend.task(id)).isEmpty());
        QCOMPARE(store.task(id)->title, QString("Final draft"));

        backend.undo();
        QCOMPARE(store.task(id)->title, QString("Draft"));
    }

    void editorSetsDueDatesRepeatsAndSubtasks() {
        // Ten in the morning on Thursday the 24th, in Chicago.
        TaskStore store(":memory:", [] { return QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs); });
        store.setTimeZone(QTimeZone("America/Chicago"));
        Backend backend(&store);
        QCOMPARE(backend.duePresets(), QStringList({"2026-12-24", "2026-12-25", "2026-12-28"}));
        QCOMPARE(backend.capture("Renew the lease"), QString());
        const QString id = backend.selectedId();
        auto due = [&] { return isoDate(store.task(id)->dueDate); };
        QCOMPARE(backend.task(id).value("dueDate").toString(), QString());
        QCOMPARE(backend.task(id).value("recurrence").toString(), QString("none"));

        // A date alone is all day: local midnight, as the other apps write it.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-31"}}), QString());
        QCOMPARE(due(), QString("2026-12-31T06:00:00.000Z"));
        QCOMPARE(backend.task(id).value("dueDate").toString(), QString("2026-12-31"));
        QCOMPARE(backend.task(id).value("dueTime").toString(), QString());
        // A time rides the same instant; a new date keeps it; clearing it is all day again.
        QCOMPARE(saveWith(backend, id, {{"dueTime", "14:30"}}), QString());
        QCOMPARE(due(), QString("2026-12-31T20:30:00.000Z"));
        QCOMPARE(backend.task(id).value("dueTime").toString(), QString("14:30"));
        QCOMPARE(saveWith(backend, id, {{"dueDate", " 2027-01-04 "}}), QString());
        QCOMPARE(due(), QString("2027-01-04T20:30:00.000Z"));
        QCOMPARE(saveWith(backend, id, {{"dueTime", "9:05"}}), QString());
        QCOMPARE(due(), QString("2027-01-04T15:05:00.000Z"));
        QCOMPARE(saveWith(backend, id, {{"dueTime", ""}}), QString());
        QCOMPARE(due(), QString("2027-01-04T06:00:00.000Z"));

        // What is not a date or a time is said, and nothing is saved.
        QVERIFY(!saveWith(backend, id, {{"dueDate", "31/12/2026"}}).isEmpty());
        QVERIFY(!saveWith(backend, id, {{"dueDate", "2026-02-30"}}).isEmpty());
        QVERIFY(!saveWith(backend, id, {{"dueTime", "25:00"}}).isEmpty());
        QVERIFY(!saveWith(backend, id, {{"dueDate", ""}, {"dueTime", "14:30"}}).isEmpty());
        QCOMPARE(due(), QString("2027-01-04T06:00:00.000Z"));
        QCOMPARE(saveWith(backend, id, {{"dueDate", ""}}), QString());
        QVERIFY(!store.task(id)->dueDate.isValid());

        // How often it repeats; a word that is not one of the four changes nothing.
        QCOMPARE(saveWith(backend, id, {{"recurrence", "weekly"}}), QString());
        QCOMPARE(store.task(id)->recurrence, QString("weekly"));
        QCOMPARE(saveWith(backend, id, {{"recurrence", "yearly"}}), QString());
        QCOMPARE(store.task(id)->recurrence, QString("weekly"));

        // Subtasks in the order given: blank ones dropped, a known one kept
        // as it is, and one still being typed added at the end.
        const QVariantList rows{QVariantMap{{"id", ""}, {"title", "  Find the form "}, {"completed", false}},
                                QVariantMap{{"id", ""}, {"title", "   "}, {"completed", false}},
                                QVariantMap{{"id", "keep-me"}, {"title", "Sign it"}, {"completed", true}}};
        QCOMPARE(saveWith(backend, id, {{"subtasks", rows}, {"typedSubtask", " Post it "}}), QString());
        const QList<Subtask> subtasks = store.task(id)->subtasks;
        QCOMPARE(subtasks.size(), 3);
        QCOMPARE(subtasks[0].title, QString("Find the form"));
        QVERIFY(!subtasks[0].id.isEmpty() && !subtasks[0].completed);
        QCOMPARE(subtasks[1].id, QString("keep-me"));
        QVERIFY(subtasks[1].completed);
        QCOMPARE(subtasks[2].title, QString("Post it"));
        QCOMPARE(backend.task(id).value("subtasks").toList().size(), 3);
        // Saved again untouched, they keep their ids.
        QCOMPARE(saveWith(backend, id, {}), QString());
        QCOMPARE(store.task(id)->subtasks[0].id, subtasks[0].id);

        QVariantList many;
        for (int i = 0; i < 51; ++i)
            many << QVariantMap{{"id", ""}, {"title", QString("Step %1").arg(i)}, {"completed", false}};
        QVERIFY(!saveWith(backend, id, {{"subtasks", many}}).isEmpty());
        many.removeLast();
        // At fifty there is no room for the one still being typed, and it is not an error.
        QCOMPARE(saveWith(backend, id, {{"subtasks", many}, {"typedSubtask", "One more"}}), QString());
        QCOMPARE(store.task(id)->subtasks.size(), 50);
        QVERIFY(!saveWith(backend, id, {{"subtasks", QVariantList{QVariantMap{{"title", QString(101, 'x')}}}}}).isEmpty());

        // How the editor reads a date back, and steps one.
        QVERIFY(backend.describeDue("2026-12-31", "", "en").contains("2026"));
        QVERIFY(backend.describeDue("2026-12-31", "14:30", "en").size() > backend.describeDue("2026-12-31", "", "en").size());
        QCOMPARE(backend.describeDue("2026-12-31", "late", "en"), backend.describeDue("2026-12-31", "", "en"));
        QCOMPARE(backend.describeDue("soon", "", "en"), QString());
        QCOMPARE(backend.shiftDate("2026-12-31", 1), QString("2027-01-01"));
        QCOMPARE(backend.shiftDate("2026-03-01", -1), QString("2026-02-28"));
        QCOMPARE(backend.shiftDate("", 1), QString("2026-12-24"));
    }

    void aDueDateLeftAloneIsKeptToTheMillisecond() {
        TaskStore store(":memory:", [] { return importTime; });
        store.setTimeZone(QTimeZone("America/Chicago"));
        Backend backend(&store);
        // As another app might have left it: seconds on the due date, a
        // reminder already sent and a snooze running.
        bool applied = false;
        store.importBackup(backupOf({{"tasks", QJsonArray{row("bank-1", "Call the bank", {{"dueDate", "2026-12-30T20:30:45.123Z"},
                                                                                     {"notificationSent", true},
                                                                                     {"snoozedUntil", "2026-12-30T21:00:00.000Z"}})}}}),
                           false, &applied);
        QVERIFY(applied);
        QCOMPARE(backend.task("bank-1").value("dueTime").toString(), QString("14:30"));

        QCOMPARE(saveWith(backend, "bank-1", {{"title", "Call the bank back"}}), QString());
        QCOMPARE(isoDate(store.task("bank-1")->dueDate), QString("2026-12-30T20:30:45.123Z"));
        QVERIFY(store.task("bank-1")->notificationSent);
        QVERIFY(store.task("bank-1")->snoozedUntil.isValid());

        // Moved to another day it keeps its time of day, and it is one to be
        // reminded of again.
        QCOMPARE(saveWith(backend, "bank-1", {{"dueDate", "2026-12-31"}}), QString());
        QCOMPARE(isoDate(store.task("bank-1")->dueDate), QString("2026-12-31T20:30:45.123Z"));
        QVERIFY(!store.task("bank-1")->notificationSent);
        QVERIFY(!store.task("bank-1")->snoozedUntil.isValid());
    }

    void completingARepeatIsOneStepToUndo() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        store.setTimeZone(QTimeZone("America/Chicago"));
        Backend backend(&store);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        QCOMPARE(backend.capture("Water the plants *"), QString());
        const QString id = backend.selectedId();
        const QVariantList steps{QVariantMap{{"id", ""}, {"title", "Fill the can"}, {"completed", true}},
                                 QVariantMap{{"id", ""}, {"title", "Balcony too"}, {"completed", false}}};
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-24"}, {"dueTime", "18:00"}, {"recurrence", "weekly"},
                                        {"subtasks", steps}}),
                 QString());

        // What the pane shows of it: due today at six, weekly, one of two done.
        auto *schedule = qobject_cast<TaskListModel *>(backend.quadrants().at(1));
        QVERIFY(schedule);
        auto shown = [&](int line, int role) { return schedule->data(schedule->index(line), role); };
        QCOMPARE(schedule->count(), 1);
        QVERIFY(shown(0, TaskListModel::HasDueRole).toBool());
        QCOMPARE(shown(0, TaskListModel::DueDaysRole).toInt(), 0);
        QCOMPARE(shown(0, TaskListModel::DueMinutesRole).toInt(), 18 * 60);
        QCOMPARE(shown(0, TaskListModel::RepeatRole).toString(), QString("weekly"));
        QCOMPARE(shown(0, TaskListModel::SubtasksDoneRole).toInt(), 1);
        QCOMPARE(shown(0, TaskListModel::SubtaskCountRole).toInt(), 2);

        backend.toggleCompleted(id);
        QCOMPARE(backend.taskCount(), 2);
        QVERIFY(store.task(id)->completed);
        QCOMPARE(notices.size(), 1);
        QVERIFY(notices.first().contains("Water the plants"));
        // The next one is on top, still to do, a week on, with nothing ticked.
        const QString following = shown(0, TaskListModel::TaskIdRole).toString();
        QVERIFY(following != id);
        QCOMPARE(shown(0, TaskListModel::DueDaysRole).toInt(), 7);
        QCOMPARE(shown(0, TaskListModel::SubtasksDoneRole).toInt(), 0);

        // One undo takes back both the tick and the task it made; one redo
        // returns both, and makes no third.
        backend.undo();
        QCOMPARE(backend.taskCount(), 1);
        QVERIFY(!store.task(id)->completed);
        QCOMPARE(backend.selectedId(), id);
        backend.redo();
        QCOMPARE(backend.taskCount(), 2);
        QVERIFY(store.task(id)->completed);
        QVERIFY(store.task(following).has_value());
        QVERIFY(!backend.canRedo());

        // Bringing a finished one back by hand leaves the next in place.
        backend.toggleCompleted(id);
        QCOMPARE(backend.taskCount(), 2);
        QCOMPARE(notices.size(), 1);
    }

    void whatIsDueIsCountedFromToday() {
        QDateTime clock = QDateTime::fromString("2026-12-24T22:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        Backend backend(&store);
        QSignalSpy turned(&backend, &Backend::todayChanged);
        QCOMPARE(backend.capture("File the report"), QString());
        const QString id = backend.selectedId();
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-25"}}), QString());
        auto *eliminate = qobject_cast<TaskListModel *>(backend.quadrants().at(3));
        auto days = [&] { return eliminate->data(eliminate->index(0), TaskListModel::DueDaysRole).toInt(); };
        QCOMPARE(days(), 1);

        // Still the same day: nothing is worked out again.
        clock = clock.addSecs(3600);
        backend.checkDay();
        QCOMPARE(turned.count(), 0);
        // Past midnight it is due today, then overdue, and the quick dates move on.
        clock = clock.addSecs(2 * 3600);
        backend.checkDay();
        QCOMPARE(turned.count(), 1);
        QCOMPARE(days(), 0);
        QCOMPARE(backend.duePresets().first(), QString("2026-12-25"));
        clock = clock.addDays(1);
        backend.checkDay();
        QCOMPARE(days(), -1);
    }

    void searchFindsWhatIsStillToDo() {
        QDateTime clock = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        Backend backend(&store);
        QCOMPARE(backend.capture("Book the venue !! #Offsite"), QString());
        QCOMPARE(backend.capture("Email the caterer https://example.com/menu"), QString());
        QCOMPARE(backend.capture("Venue deposit paid"), QString());
        backend.toggleCompleted(backend.selectedId());
        bool applied = false;
        store.importBackup(backupOf({{"tasks", QJsonArray{row("sub-1", "Plan the day", {{"subtasks", QJsonArray{QJsonObject{
                               {"id", "st-1"}, {"title", "Order the VENUE signs"}, {"completed", false}}}}})}}}),
                           false, &applied);
        QVERIFY(applied);

        auto titles = [&](const QString &query) {
            QStringList found;
            for (const QVariant &entry : backend.find(query))
                found << entry.toMap().value("title").toString();
            return found;
        };
        // Title and subtasks, whatever the case; what is done is not offered.
        // Soonest due first, and then the newest.
        QCOMPARE(titles("  venue "), QStringList({"Book the venue", "Plan the day"}));
        QCOMPARE(titles("offsite"), QStringList{"Book the venue"});
        QCOMPARE(titles("example.com"), QStringList{"Email the caterer"});
        QCOMPARE(titles("nothing like this"), QStringList());
        QCOMPARE(titles("   "), QStringList());
        QCOMPARE(backend.find("e", 1).size(), 1);
        const QVariantMap first = backend.find("book").first().toMap();
        QCOMPARE(first.value("quadrant").toInt(), 0);
        QCOMPARE(first.value("detail").toString(), QString("#offsite"));
    }

    void exportWritesAndImportReadsBack() {
        QTemporaryDir dir;
        English english;
        const QString path = dir.filePath("backup.json");
        AnsweringPicker picker;
        TaskStore store(":memory:", [] { return importTime; });
        Backend backend(&store, &picker);
        QStringList notices, problems;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        connect(&backend, &Backend::problem, this, [&](const QString &text) { problems << text; });
        QCOMPARE(backend.capture("Ship the deck !! #work"), QString());
        QCOMPARE(backend.capture("Sort the bookmarks"), QString());
        backend.remove(backend.selectedId());
        notices.clear();

        // A dismissed dialog changes nothing.
        backend.chooseExport();
        QCOMPARE(picker.asked, 1);
        QCOMPARE(picker.suggested.fileName(), QString("gsd-backup-2026-12-24.json"));
        QVERIFY(!backend.busy());

        picker.answer = QUrl::fromLocalFile(path);
        backend.chooseExport();
        QVERIFY(backend.busy());
        QTRY_COMPARE(notices.size(), 1);
        QVERIFY(!backend.busy());
        QCOMPARE(notices.first(), QString("1 task exported to backup.json."));
        const BackupImport written = BackupFile::read(read(path), importTime);
        QCOMPARE(written.problem, BackupImport::Problem::None);
        QCOMPARE(titlesOf(written.backup.tasks), QStringList{"Ship the deck"});
        QCOMPARE(written.backup.deletedTasks->size(), 1);
        QVERIFY(!written.backup.archivedTasks.has_value());

        // Into a store that already has the same task: Merge keeps both.
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        QVariantMap pending = backend.pendingImport();
        QCOMPARE(pending.value("file").toString(), QString("backup.json"));
        QCOMPARE(pending.value("tasks").toInt(), 1);
        QCOMPARE(pending.value("skipped").toInt(), 0);
        QCOMPARE(pending.value("removes").toInt(), 0);
        QVERIFY(!pending.value("replaceRefused").toBool());
        QCOMPARE(store.tasks().size(), 1); // nothing yet: the choice is still open
        QVERIFY(backend.canUndo());
        backend.applyImport(false);
        QVERIFY(backend.pendingImport().isEmpty());
        QCOMPARE(store.tasks().size(), 2);
        QCOMPARE(notices.last(), QString("1 task imported."));
        // The steps from before the import are no longer there to undo.
        QVERIFY(!backend.canUndo());

        // Replace says what it would remove before it does, and Cancel keeps it all.
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        QCOMPARE(backend.pendingImport().value("removes").toInt(), 1);
        backend.cancelImport();
        QVERIFY(backend.pendingImport().isEmpty());
        QCOMPARE(store.tasks().size(), 2);
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        backend.applyImport(true);
        QCOMPARE(titlesOf(store.tasks()), QStringList{"Ship the deck"});
        QVERIFY(problems.isEmpty());
    }

    void importSaysWhatIsWrongWithAFile() {
        QTemporaryDir dir;
        English english;
        AnsweringPicker picker;
        TaskStore store(":memory:", [] { return importTime; });
        Backend backend(&store, &picker);
        QStringList notices, problems;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        connect(&backend, &Backend::problem, this, [&](const QString &text) { problems << text; });
        QCOMPARE(backend.capture("Mine"), QString());

        picker.answer = QUrl::fromLocalFile(dir.filePath("missing.json"));
        backend.chooseImport();
        QTRY_COMPARE(problems.size(), 1);
        QVERIFY(write(dir.filePath("notes.json"), "{\"notes\": []}"));
        picker.answer = QUrl::fromLocalFile(dir.filePath("notes.json"));
        backend.chooseImport();
        QTRY_COMPARE(problems.size(), 2);
        QVERIFY(problems.last().contains("not a GSD backup"));
        QVERIFY(backend.pendingImport().isEmpty());

        // Another app's export: Merge has nothing to add and says what it
        // left out; Replace is refused, and nothing is removed.
        QVERIFY(write(dir.filePath("other.json"), "{\"tasks\": [{\"id\": \"x1\", \"name\": \"Not ours\"}]}"));
        picker.answer = QUrl::fromLocalFile(dir.filePath("other.json"));
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        QVERIFY(backend.pendingImport().value("replaceRefused").toBool());
        QCOMPARE(backend.pendingImport().value("skipped").toInt(), 1);
        backend.applyImport(true);
        QCOMPARE(problems.size(), 3);
        QCOMPARE(store.tasks().size(), 1);

        // What the other clients write reads here, its smart view included.
        picker.answer = QUrl::fromLocalFile(QFINDTESTDATA("fixtures/cross-platform/web-backup-2.1.0.json"));
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        QCOMPARE(backend.pendingImport().value("views").toInt(), 1);
        backend.applyImport(false);
        QCOMPARE(store.tasks().size(), 3);
        QCOMPARE(store.customViews().size(), 1);
        QVERIFY(notices.last().startsWith("2 tasks imported."));
        QVERIFY(notices.last().contains("1 smart view came with them."));

        // A folder that cannot be written to fails the export, out loud.
        picker.answer = QUrl::fromLocalFile(dir.filePath("no/such/folder/backup.json"));
        backend.chooseExport();
        QTRY_COMPARE(problems.size(), 4);
        QVERIFY(!backend.busy());

        // With no file dialog at all, that is said too.
        Backend bare(&store);
        QStringList bareProblems;
        connect(&bare, &Backend::problem, this, [&](const QString &text) { bareProblems << text; });
        bare.chooseImport();
        bare.chooseExport();
        QCOMPARE(bareProblems.size(), 2);
    }

    void theArchiveAndTheTrashHoldWhatIsPutAway() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        QDateTime clock = QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs);
        QString done, open, gone;
        {
            TaskStore store(path, [&] { return clock = clock.addSecs(1); });
            done = store.add(taskOf("", "Finished"))->id;
            open = store.add(taskOf("", "Still to do"))->id;
            gone = store.add(taskOf("", "Deleted"))->id;
            store.setCompleted(done, true);
            const Task finished = *store.task(done);

            // Only what is finished can be put away; the rest is passed over.
            QCOMPARE(store.archive({open, done, "nope"}), QStringList{done});
            QCOMPARE(store.tasks().size(), 2);
            QCOMPARE(store.archived().size(), 1);
            QCOMPARE(store.archived().first().archivedAt, clock);
            QVERIFY(!store.task(done).has_value());
            QVERIFY(store.archive({open}).isEmpty());
            // An id is in one place only: the archived one cannot be added again.
            QVERIFY(!store.add(taskOf(done, "Again")).has_value());

            // Back as it was, but for a new stamp, by which the other apps
            // see that it returned.
            QVERIFY(store.unarchive(done));
            QCOMPARE(store.task(done)->updatedAt, clock);
            QCOMPARE(store.task(done)->completedAt, finished.completedAt);
            QVERIFY(store.archived().isEmpty());
            QVERIFY(!store.unarchive(done));
            QCOMPARE(store.archive({done}), QStringList{done});

            QVERIFY(store.remove(gone));
            QCOMPARE(store.trashed().size(), 1);
        }
        {
            // Both are still there after a restart, and an export carries them.
            TaskStore store(path, [&] { return clock; });
            QCOMPARE(store.tasks().size(), 1);
            QCOMPARE(store.archived().size(), 1);
            QCOMPARE(store.trashed().size(), 1);
            const Backup backup = store.backup();
            QVERIFY(backup.archivedTasks.has_value());
            QCOMPARE(backup.archivedTasks->first().task.id, done);

            // Deleted for good, there is nothing to bring back.
            QVERIFY(!store.deleteArchived(gone));
            QVERIFY(store.deleteArchived(done));
            QVERIFY(!store.unarchive(done));
            QVERIFY(!store.deleteTrashed(done));
            QVERIFY(store.deleteTrashed(gone));
            QVERIFY(!store.restore(gone));
            QCOMPARE(store.emptyTrash(), 0);
            QVERIFY(store.remove(open));
            QCOMPARE(store.emptyTrash(), 1);
            QVERIFY(store.trashed().isEmpty() && store.tasks().isEmpty());
        }
        TaskStore store(path, [&] { return clock; });
        QVERIFY(store.tasks().isEmpty() && store.archived().isEmpty() && store.trashed().isEmpty());
    }

    void archivingCanBeTakenBack() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        store.setTimeZone(QTimeZone::UTC);
        Backend backend(&store);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        auto *archive = qobject_cast<ShelfModel *>(backend.archived());
        auto *trash = qobject_cast<ShelfModel *>(backend.trashed());
        QVERIFY(archive && trash);

        QStringList ids;
        for (const QString &title : {QString("One !!"), QString("Two *"), QString("Three")}) {
            QCOMPARE(backend.capture(title), QString());
            ids << backend.selectedId();
        }
        // A task still to do stays where it is, and the window says why.
        backend.archive(ids[0]);
        QCOMPARE(archive->count(), 0);
        QCOMPARE(notices.size(), 1);

        backend.toggleCompleted(ids[0]);
        backend.archive(ids[0]);
        QCOMPARE(archive->count(), 1);
        QCOMPARE(backend.taskCount(), 2);
        QCOMPARE(archive->idAt(0), ids[0]);
        QCOMPARE(archive->titleAt(0), QString("One"));
        QCOMPARE(archive->data(archive->index(0), ShelfModel::QuadrantRole).toInt(), 0);
        QCOMPARE(archive->data(archive->index(0), ShelfModel::DayRole).toString(), QString("2026-12-24"));
        QVERIFY(notices.last().contains("One"));
        backend.undo();
        QCOMPARE(archive->count(), 0);
        QVERIFY(store.task(ids[0])->completed);
        backend.redo();
        QCOMPARE(archive->count(), 1);

        // Every completed task at once is one step, and says how many went.
        backend.archiveCompleted();
        QVERIFY(notices.last().contains("no completed tasks"));
        backend.toggleCompleted(ids[1]);
        backend.toggleCompleted(ids[2]);
        backend.archiveCompleted();
        QCOMPARE(archive->count(), 3);
        QCOMPARE(backend.taskCount(), 0);
        QVERIFY(notices.last().startsWith("2 completed tasks archived."));
        backend.undo();
        QCOMPARE(archive->count(), 1);
        QCOMPARE(backend.taskCount(), 2);
        backend.redo();
        QCOMPARE(archive->count(), 3);

        // Restored from the archive it is a task again, and that undoes too.
        backend.restoreArchived(ids[1]);
        QCOMPARE(backend.taskCount(), 1);
        QVERIFY(store.task(ids[1])->completed);
        backend.undo();
        QCOMPARE(archive->count(), 3);
        backend.redo();
        QCOMPARE(backend.taskCount(), 1);

        // The trash counts each task's days: thirty after the day it was
        // deleted, and the last of them says so.
        backend.remove(ids[1]);
        QCOMPARE(trash->count(), 1);
        auto daysLeft = [&] { return trash->data(trash->index(0), ShelfModel::DaysLeftRole).toInt(); };
        QCOMPARE(daysLeft(), 30);
        clock = clock.addDays(29);
        backend.checkDay();
        QCOMPARE(daysLeft(), 1);
        clock = clock.addDays(1);
        backend.checkDay();
        QCOMPARE(trash->count(), 1);
        QCOMPARE(daysLeft(), 0);
        // The day after, it is gone without being asked.
        clock = clock.addDays(1);
        backend.checkDay();
        QCOMPARE(trash->count(), 0);
    }

    void whatIsDeletedForGoodIsNotUndone() {
        QDateTime clock = QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        Backend backend(&store);
        auto *trash = qobject_cast<ShelfModel *>(backend.trashed());
        QStringList ids;
        for (const QString &title : {QString("Keep"), QString("Lose"), QString("Shred"), QString("Burn")}) {
            QCOMPARE(backend.capture(title), QString());
            ids << backend.selectedId();
        }
        backend.remove(ids[1]);
        backend.remove(ids[2]);
        QCOMPARE(trash->count(), 2);
        // The newest deletion is on top.
        QCOMPARE(trash->idAt(0), ids[2]);

        // Brought back from the trash, with a step that puts it back there.
        backend.restoreTrashed(ids[1]);
        QCOMPARE(backend.taskCount(), 3);
        backend.undo();
        QCOMPARE(trash->count(), 2);

        // Deleted for good: the steps that made, deleted and restored it go
        // with it, and the ones about other tasks stay in order.
        backend.deleteTrashed(ids[1]);
        QCOMPARE(trash->count(), 1);
        QVERIFY(!backend.canRedo());
        backend.undo(); // takes back deleting "Shred"
        QVERIFY(store.task(ids[2]).has_value());
        backend.undo(); // takes back capturing "Burn"
        QVERIFY(!store.task(ids[3]).has_value());
        backend.redo();
        QVERIFY(store.task(ids[3]).has_value());

        // Emptying the trash forgets whatever was in it.
        backend.remove(ids[2]);
        backend.remove(ids[3]);
        backend.emptyTrash();
        QCOMPARE(trash->count(), 0);
        while (backend.canUndo())
            backend.undo();
        // Only "Keep" was ever undoable to nothing: its capture is taken back.
        QCOMPARE(backend.taskCount(), 0);
        QCOMPARE(trash->count(), 1);
        QCOMPARE(trash->idAt(0), ids[0]);

        // The archive's delete is as final.
        backend.redo();
        backend.toggleCompleted(ids[0]);
        backend.archive(ids[0]);
        backend.deleteArchived(ids[0]);
        QVERIFY(!backend.canUndo());
        QCOMPARE(qobject_cast<ShelfModel *>(backend.archived())->count(), 0);
        QCOMPARE(backend.taskCount(), 0);
    }

    void theStoreKeepsHowThisDeviceReminds() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        QDateTime clock = QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs);
        QString id;
        {
            TaskStore store(path, [&] { return clock; });
            QVERIFY(store.reminderSettings().enabled);
            QCOMPARE(store.reminderSettings().defaultReminder, 15);
            QVERIFY(!store.reminderSettings().quietStart.isValid());
            // A new task is written with the default offset, as a number.
            const Task added = *store.add(taskOf("", "Remind me"));
            id = added.id;
            QCOMPARE(added.notifyBefore, std::optional<int>(15));
            QCOMPARE(added.toJson().value("notifyBefore").toInt(-1), 15);

            ReminderSettings settings;
            settings.enabled = false;
            settings.defaultReminder = 60;
            settings.setQuietHours("22:00", "07:00");
            store.setReminderSettings(settings);
            // The task that has an offset keeps it; the next new one takes
            // the new default.
            QCOMPARE(store.task(id)->notifyBefore, std::optional<int>(15));
            QCOMPARE(store.add(taskOf("", "Later"))->notifyBefore, std::optional<int>(60));

            // A reminder that was shown is this device's note to itself:
            // the task does not count as changed.
            clock = clock.addSecs(600);
            QVERIFY(store.markReminderSent(id));
            QVERIFY(store.task(id)->notificationSent);
            QCOMPARE(store.task(id)->lastNotificationAt, clock);
            QCOMPARE(store.task(id)->updatedAt, added.updatedAt);
            QVERIFY(!store.markReminderSent("nope"));

            // A snooze is a year at most, and an invalid time ends it.
            QCOMPARE(store.snooze(id, clock.addSecs(3600))->snoozedUntil, clock.addSecs(3600));
            QCOMPARE(store.snooze(id, clock.addYears(3))->snoozedUntil, clock.addDays(365));
            QVERIFY(!store.snooze(id, {})->snoozedUntil.isValid());
            QVERIFY(!store.snooze("nope", clock).has_value());
        }
        TaskStore store(path, [&] { return clock; });
        QVERIFY(!store.reminderSettings().enabled);
        QCOMPARE(store.reminderSettings().defaultReminder, 60);
        QCOMPARE(store.reminderSettings().quietStart, QTime(22, 0));
        QCOMPARE(store.reminderSettings().quietEnd, QTime(7, 0));
        QVERIFY(store.task(id)->notificationSent);
    }

    void aReminderIsShownWhenItsTimeComes() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        RecordingNotifier notifier;
        Backend backend(&store, nullptr, &notifier);
        QStringList notices, problems, opened;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        connect(&backend, &Backend::problem, this, [&](const QString &text) { problems << text; });
        connect(&backend, &Backend::reminderOpened, this, [&](const QString &id) { opened << id; });

        QCOMPARE(backend.capture("Call the bank"), QString());
        const QString id = backend.selectedId();
        QCOMPARE(backend.capture("Something else"), QString());
        // Due at 15:00 with half an hour's warning: the reminder is for 14:30.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-24"}, {"dueTime", "15:00"}, {"reminder", 30},
                                        {"note", "Ask about the fee\nand the card"}}),
                 QString());
        const Task planned = *store.task(id);
        QCOMPARE(planned.notifyBefore, std::optional<int>(30));
        auto to = [&](const QString &time) {
            clock = QDateTime::fromString("2026-12-24T" + time + ":00.000Z", Qt::ISODateWithMs);
            backend.checkDay();
        };
        to("14:29");
        QVERIFY(notifier.shown.isEmpty());
        to("14:30");
        QCOMPARE(notifier.shown.size(), 1);
        QCOMPARE(notifier.shown.first().taskId, id);
        QCOMPARE(notifier.shown.first().title, QString("Call the bank"));
        // It says when the task is due, and the first line of its note.
        QVERIFY2(notifier.shown.first().body.startsWith("Due at "), qPrintable(notifier.shown.first().body));
        QVERIFY(notifier.shown.first().body.endsWith("\nAsk about the fee"));
        QCOMPARE(notifier.shown.first().actions, (QStringList{"default", "complete", "snooze"}));
        QCOMPARE(notices.last(), QString("Reminder: Call the bank"));
        QVERIFY(store.task(id)->notificationSent);
        QCOMPARE(store.task(id)->lastNotificationAt, clock);
        QCOMPARE(store.task(id)->updatedAt, planned.updatedAt);
        // Shown once: another look, and a later one, show nothing more.
        to("14:30");
        to("14:50");
        QCOMPARE(notifier.shown.size(), 1);

        // Snoozed from the reminder, it comes back in an hour, and the
        // task's row says so meanwhile.
        emit notifier.chosen(id, "snooze");
        QCOMPARE(store.task(id)->snoozedUntil, clock.addSecs(3600));
        QVERIFY(notices.last().contains("is snoozed until"));
        auto snoozedRow = [&] {
            auto *list = qobject_cast<TaskListModel *>(backend.quadrants().at(3));
            return list->data(list->index(list->indexOf(id)), TaskListModel::SnoozedUntilRole).toDouble();
        };
        QCOMPARE(snoozedRow(), double(clock.addSecs(3600).toMSecsSinceEpoch()));
        QCOMPARE(backend.snoozeOptions(id).size(), 7);
        QCOMPARE(backend.snoozeOptions(id).last().toMap().value("minutes").toInt(), 0);
        to("15:49");
        QCOMPARE(notifier.shown.size(), 1);
        to("15:50");
        QCOMPARE(notifier.shown.size(), 2);
        QCOMPARE(snoozedRow(), 0.0);
        QCOMPARE(backend.snoozeOptions(id).size(), 6);

        // Pressed, it brings the task up in the window.
        emit notifier.chosen(id, "default");
        QCOMPARE(opened, QStringList{id});
        QCOMPARE(backend.selectedId(), id);
        // Completed from the reminder, the task is done, and that undoes.
        QVERIFY(notifier.withdrawn.isEmpty());
        emit notifier.chosen(id, "complete");
        QVERIFY(store.task(id)->completed);
        QCOMPARE(notifier.withdrawn, QStringList{id});
        backend.undo();
        QVERIFY(!store.task(id)->completed);
        // A button for a task that is gone does nothing.
        emit notifier.chosen("nope", "complete");

        // What goes wrong showing one is said in the window.
        QVERIFY(problems.isEmpty());
        emit notifier.failed("nobody answered");
        QCOMPARE(problems.last(), QString("A reminder could not be shown: nobody answered"));
    }

    void aChangedTaskIsRemindedOfAfresh() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        RecordingNotifier notifier;
        Backend backend(&store, nullptr, &notifier);
        auto to = [&](const QString &when) {
            clock = QDateTime::fromString(when + ":00.000Z", Qt::ISODateWithMs);
            backend.checkDay();
        };
        QCOMPARE(backend.capture("Pay the rent"), QString());
        const QString id = backend.selectedId();

        // A day with no time reminds at nine that morning, whatever the
        // offset under a day.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-25"}}), QString());
        QCOMPARE(backend.task(id).value("reminder").toInt(), 15);
        to("2026-12-25T08:59");
        QVERIFY(notifier.shown.isEmpty());
        to("2026-12-25T09:00");
        QCOMPARE(notifier.shown.size(), 1);
        QCOMPARE(notifier.shown.last().body, QString("Due today"));

        // Moved to another day, it is reminded of again; saved with nothing
        // moved, it is not.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-26"}, {"dueTime", "10:00"}}), QString());
        QVERIFY(!store.task(id)->notificationSent);
        to("2026-12-26T09:45");
        QCOMPARE(notifier.shown.size(), 2);
        QCOMPARE(saveWith(backend, id, {{"title", "Pay the rent today"}}), QString());
        QVERIFY(store.task(id)->notificationSent);
        // A new offset asks again as well.
        QCOMPARE(saveWith(backend, id, {{"reminder", 5}}), QString());
        QVERIFY(!store.task(id)->notificationSent);
        to("2026-12-26T09:55");
        QCOMPARE(notifier.shown.size(), 3);

        // No reminder switches the task's off and keeps the offset for the
        // day it is switched back on.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-27"}, {"reminder", -1}}), QString());
        QVERIFY(!store.task(id)->notificationEnabled);
        QCOMPARE(store.task(id)->notifyBefore, std::optional<int>(5));
        QCOMPARE(backend.task(id).value("reminder").toInt(), -1);
        to("2026-12-27T11:00");
        QCOMPARE(notifier.shown.size(), 3);

        // An offset from another app is offered as it is, between the others.
        Task odd = *store.task(id);
        odd.notifyBefore = 45;
        odd.notificationEnabled = true;
        QVERIFY(store.update(odd).has_value());
        QStringList offered;
        for (const QVariant &option : backend.task(id).value("reminderOptions").toList())
            offered << option.toMap().value("minutes").toString();
        QCOMPARE(offered, (QStringList{"-1", "0", "5", "15", "30", "45", "60", "120", "1440"}));
        QCOMPARE(backend.reminderLabel(-1), QString("No reminder"));
        QCOMPARE(backend.reminderLabel(0), QString("At the due time"));
        QCOMPARE(backend.reminderLabel(1), QString("1 minute before"));
        QCOMPARE(backend.reminderLabel(45), QString("45 minutes before"));
        QCOMPARE(backend.reminderLabel(60), QString("1 hour before"));
        QCOMPARE(backend.reminderLabel(2880), QString("2 days before"));

        // With reminders off for the device, nothing is shown, and a task
        // that comes due meanwhile is not shown late when they come back.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-28"}, {"dueTime", "10:00"}, {"reminder", 0}}), QString());
        backend.setRemindersOn(false);
        QVERIFY(!backend.remindersOn());
        to("2026-12-28T10:00");
        QCOMPARE(notifier.shown.size(), 3);
        to("2026-12-28T13:00");
        backend.setRemindersOn(true);
        QCOMPARE(notifier.shown.size(), 3);

        // A snooze is undone like any other change, and ended on request.
        backend.snooze(id, 180);
        QCOMPARE(store.task(id)->snoozedUntil, clock.addSecs(3 * 3600));
        backend.snooze(id, 0);
        QVERIFY(!store.task(id)->snoozedUntil.isValid());
        backend.undo();
        QCOMPARE(store.task(id)->snoozedUntil, clock.addSecs(3 * 3600));
    }

    void remindersGoToTheDesktopsNotificationService() {
        // A connection between the two ends alone, with no bus in between,
        // so this runs wherever the tests do.
        QDBusServer server(QString("unix:abstract=gsd-tests-%1").arg(QCoreApplication::applicationPid()));
        QVERIFY2(server.isConnected(), qPrintable(server.lastError().message()));
        StandInNotifications desktop;
        std::optional<QDBusConnection> serverSide;
        connect(&server, &QDBusServer::newConnection, this, [&](const QDBusConnection &connection) {
            serverSide = connection;
            QVERIFY(serverSide->registerObject("/org/freedesktop/Notifications", &desktop,
                                               QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals));
        });
        QDBusConnection client = QDBusConnection::connectToPeer(server.address(), "gsd-test-notifications");
        QVERIFY2(client.isConnected(), qPrintable(client.lastError().message()));
        QTRY_VERIFY(serverSide.has_value());

        DesktopNotifier notifier(client, QString());
        QList<QStringList> chosen;
        QStringList failures;
        connect(&notifier, &Notifier::chosen, this,
                [&](const QString &id, const QString &action) { chosen << QStringList{id, action}; });
        connect(&notifier, &Notifier::failed, this, [&](const QString &reason) { failures << reason; });

        notifier.show("task-one", "Call the bank", "Due at 3:00 PM",
                      {{"default", "Open"}, {"complete", "Complete"}, {"snooze", "Snooze 1 hour"}});
        QTRY_COMPARE(desktop.notified.size(), 1);
        const QVariantList first = desktop.notified.first();
        QCOMPARE(first[0].toString(), QString("GSD"));
        QCOMPARE(first[1].toUInt(), 0u);
        QCOMPARE(first[2].toString(), QString("gsd"));
        QCOMPARE(first[3].toString(), QString("Call the bank"));
        QCOMPARE(first[4].toString(), QString("Due at 3:00 PM"));
        QCOMPARE(first[5].toStringList(),
                 (QStringList{"default", "Open", "complete", "Complete", "snooze", "Snooze 1 hour"}));
        QCOMPARE(first[6].toMap().value("desktop-entry").toString(), QString("gsd"));
        QCOMPARE(first[7].toInt(), -1);

        // Only our own reminders' buttons are heard, and each is matched
        // back to its task.
        emit desktop.ActionInvoked(7, "complete");
        emit desktop.ActionInvoked(41, "snooze");
        QTRY_COMPARE(chosen.size(), 1);
        QCOMPARE(chosen.first(), (QStringList{"task-one", "snooze"}));

        // Shown again, it takes the place of the one that is up.
        notifier.show("task-one", "Call the bank", "Due at 3:00 PM", {});
        QTRY_COMPARE(desktop.notified.size(), 2);
        QCOMPARE(desktop.notified.last()[1].toUInt(), 41u);

        // The token that comes with a press lets the window come forward.
        qunsetenv("XDG_ACTIVATION_TOKEN");
        emit desktop.ActivationToken(41, "token-for-us");
        emit desktop.ActionInvoked(41, "default");
        QTRY_COMPARE(chosen.size(), 2);
        QCOMPARE(qgetenv("XDG_ACTIVATION_TOKEN"), QByteArray("token-for-us"));
        qunsetenv("XDG_ACTIVATION_TOKEN");

        // Withdrawn, it is closed there; closed there, it is forgotten here.
        notifier.withdraw("task-one");
        QTRY_COMPARE(desktop.closed, QList<uint>{41});
        notifier.withdraw("task-one");
        notifier.show("task-two", "Pay the rent", "Due today", {});
        QTRY_COMPARE(desktop.notified.size(), 3);
        const uint second = 43;
        emit desktop.NotificationClosed(second, 2);
        emit desktop.ActionInvoked(second, "complete");
        QTest::qWait(100);
        QCOMPARE(chosen.size(), 2);
        QCOMPARE(desktop.closed.size(), 1);
        QVERIFY(failures.isEmpty());

        // With nobody there to show it, the reminder says so.
        QDBusConnection::disconnectFromPeer("gsd-test-notifications");
        DesktopNotifier alone(QDBusConnection("gsd-test-nobody"), QString());
        connect(&alone, &Notifier::failed, this, [&](const QString &reason) { failures << reason; });
        alone.show("task-one", "Call the bank", "", {});
        QTRY_COMPARE(failures.size(), 1);
    }

    void theNextReminderIsArmedForWhenTheAppIsClosed() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        RecordingNotifier notifier;
        RecordingWakeTimer wake;
        Backend backend(&store, nullptr, &notifier, &wake);
        QStringList problems;
        connect(&backend, &Backend::problem, this, [&](const QString &text) { problems << text; });
        auto at = [](const QString &time) { return QDateTime::fromString("2026-12-24T" + time + ":00.000Z", Qt::ISODateWithMs); };

        // Set up from the start, with nothing ahead yet.
        QVERIFY(backend.canRemindWhenClosed() && backend.remindWhenClosed());
        QCOMPARE(wake.enabled, QList<bool>{true});
        QVERIFY(!wake.armed.last().isValid());

        // Each change that moves the next reminder arms its time.
        QCOMPARE(backend.capture("Call the bank"), QString());
        const QString bank = backend.selectedId();
        QCOMPARE(saveWith(backend, bank, {{"dueDate", "2026-12-24"}, {"dueTime", "15:00"}, {"reminder", 30}}), QString());
        QCOMPARE(wake.armed.last(), at("14:30"));
        QCOMPARE(backend.capture("Pay the rent"), QString());
        const QString rent = backend.selectedId();
        QCOMPARE(saveWith(backend, rent, {{"dueDate", "2026-12-24"}, {"dueTime", "13:00"}, {"reminder", 0}}), QString());
        QCOMPARE(wake.armed.last(), at("13:00"));
        backend.toggleCompleted(rent);
        QCOMPARE(wake.armed.last(), at("14:30"));

        // Once shown here, the next one is armed, or none.
        clock = at("14:30");
        backend.checkDay();
        QCOMPARE(notifier.shown.size(), 1);
        QVERIFY(!wake.armed.last().isValid());

        // Only while GSD is open: what was set up is taken away, and
        // nothing more is armed. Back on, it is set up again.
        backend.toggleCompleted(rent);
        QCOMPARE(saveWith(backend, rent, {{"dueTime", "18:00"}}), QString());
        QCOMPARE(wake.armed.last(), at("18:00"));
        const qsizetype armedSoFar = wake.armed.size();
        backend.setRemindWhenClosed(false);
        QCOMPARE(wake.enabled.last(), false);
        QCOMPARE(store.setting("remindWhenClosed"), QString("0"));
        QCOMPARE(saveWith(backend, rent, {{"dueTime", "19:00"}}), QString());
        QCOMPARE(wake.armed.size(), armedSoFar);
        backend.setRemindWhenClosed(true);
        QCOMPARE(wake.enabled.last(), true);
        QCOMPARE(wake.armed.last(), at("19:00"));
        // With reminders off altogether there is nothing to wake for.
        backend.setRemindersOn(false);
        QCOMPARE(wake.enabled.last(), false);
        backend.setRemindersOn(true);
        QCOMPARE(wake.enabled.last(), true);
        QCOMPARE(wake.armed.last(), at("19:00"));

        // What goes wrong setting it up is said in the window.
        emit wake.failed("no systemd here");
        QCOMPARE(problems.last(), QString("Reminders can't be set up for when GSD is closed: no systemd here"));

        // With no wake timer, as for a file of the user's choosing, it is
        // not offered.
        Backend plain(&store, nullptr, &notifier);
        QVERIFY(!plain.canRemindWhenClosed());
    }

    void remindersComeWithTheAppClosed() {
        English english;
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        auto at = [](const QString &time) { return QDateTime::fromString("2026-12-24T" + time + ":00.000Z", Qt::ISODateWithMs); };
        QString bank, rent, later;
        {
            // The app with the window, which is then closed.
            TaskStore store(path, [&] { return clock; });
            store.setTimeZone(QTimeZone::UTC);
            Backend backend(&store);
            QCOMPARE(backend.capture("Call the bank"), QString());
            bank = backend.selectedId();
            QCOMPARE(saveWith(backend, bank, {{"dueDate", "2026-12-24"}, {"dueTime", "15:00"}, {"reminder", 30}}), QString());
            QCOMPARE(backend.capture("Pay the rent"), QString());
            rent = backend.selectedId();
            QCOMPARE(saveWith(backend, rent, {{"dueDate", "2026-12-24"}, {"dueTime", "14:40"}, {"reminder", 0},
                                              {"recurrence", "monthly"}}),
                     QString());
            QCOMPARE(backend.capture("Water the plants"), QString());
            later = backend.selectedId();
            QCOMPARE(saveWith(backend, later, {{"dueDate", "2026-12-24"}, {"dueTime", "20:00"}, {"reminder", 60}}), QString());
        }
        // One run of `gsd remind`, as the timer or a login starts it.
        struct Run {
            Run(const QString &path, QDateTime &clock) : store(path, [&clock] { return clock; }) {
                store.setTimeZone(QTimeZone::UTC);
                reminders = std::make_unique<BackgroundReminders>(&store, &notifier, &wake, &app);
                QObject::connect(reminders.get(), &BackgroundReminders::finished, [this] {
                    ++finished;
                    armedByTheEnd = wake.armed.size();
                });
            }
            TaskStore store;
            RecordingNotifier notifier;
            RecordingWakeTimer wake;
            RecordingAppLink app;
            std::unique_ptr<BackgroundReminders> reminders;
            int finished = 0;
            qsizetype armedByTheEnd = -1;
        };

        {
            // A login: nothing is shown, the next one is armed, and it ends.
            Run login(path, clock);
            login.reminders->run(std::nullopt);
            QVERIFY(login.notifier.shown.isEmpty());
            QCOMPARE(login.wake.enabled, QList<bool>{true});
            QCOMPARE(login.wake.armed.last(), at("14:30"));
            QTRY_COMPARE(login.finished, 1);
            // It ends after the next one is armed, not before.
            QVERIFY(login.armedByTheEnd >= 1);
        }
        {
            // The window is up: it reminds by itself, and this run leaves
            // everything to it.
            clock = at("14:30");
            Run aside(path, clock);
            aside.app.up = true;
            aside.reminders->run(at("14:30"));
            QTRY_COMPARE(aside.finished, 1);
            QVERIFY(aside.notifier.shown.isEmpty() && aside.wake.armed.isEmpty());
        }
        // The timer goes off late, the machine having slept through two of
        // them: both are shown, the next is armed, and the run stays for
        // their buttons.
        clock = at("14:45");
        Run first(path, clock);
        first.reminders->run(at("14:30"));
        QCOMPARE(first.notifier.shown.size(), 2);
        QCOMPARE(first.wake.armed.last(), at("19:00"));
        QTest::qWait(50);
        QCOMPARE(first.finished, 0);
        QVERIFY(first.store.task(bank)->notificationSent && first.store.task(rent)->notificationSent);

        // The same timer going off twice shows nothing twice.
        {
            Run again(path, clock);
            again.reminders->run(at("14:30"));
            QVERIFY(again.notifier.shown.isEmpty());
            QTRY_COMPARE(again.finished, 1);
        }

        // Meanwhile the app is opened, a task is renamed there, and it is
        // closed again. Completed from the reminder afterwards, the task
        // keeps its new name, and the one that repeats gets its next.
        {
            TaskStore store(path, [&] { return clock; });
            Task renamed = *store.task(rent);
            renamed.title = "Pay the rent and the garage";
            QVERIFY(store.update(renamed).has_value());
        }
        emit first.notifier.chosen(rent, "complete");
        QCOMPARE(first.finished, 0);
        {
            TaskStore store(path, [&] { return clock; });
            QVERIFY(store.task(rent)->completed);
            QCOMPARE(store.task(rent)->title, QString("Pay the rent and the garage"));
            QCOMPARE(store.tasks().size(), 4);
        }
        // Snoozed from the other, its reminder is armed for an hour on,
        // and with nothing left on screen the run ends.
        emit first.notifier.chosen(bank, "snooze");
        QCOMPARE(first.wake.armed.last(), at("15:45"));
        QTRY_COMPARE(first.finished, 1);

        // The snoozed one comes back; dismissed, the run ends.
        clock = at("15:45");
        Run second(path, clock);
        second.reminders->run(at("15:45"));
        QCOMPARE(second.notifier.shown.size(), 1);
        QCOMPARE(second.notifier.shown.first().taskId, bank);
        emit second.notifier.closed(bank);
        QTRY_COMPARE(second.finished, 1);

        // Pressed with the app closed, a reminder starts it on its task;
        // with the app up by then, the button is handed over to it.
        clock = at("19:00");
        Run third(path, clock);
        third.reminders->run(at("19:00"));
        QCOMPARE(third.notifier.shown.size(), 1);
        emit third.notifier.chosen(later, "default");
        QCOMPARE(third.app.opened, QStringList{later});
        QTRY_COMPARE(third.finished, 1);
        Run fourth(path, clock);
        {
            TaskStore store(path, [&] { return clock; });
            QVERIFY(store.snooze(later, at("19:30")).has_value());
        }
        clock = at("19:30");
        fourth.store.reload();
        fourth.reminders->run(at("19:30"));
        QCOMPARE(fourth.notifier.shown.size(), 1);
        fourth.app.up = true;
        emit fourth.notifier.chosen(later, "complete");
        QCOMPARE(fourth.app.sent, (QList<QStringList>{{later, "complete"}}));
        QVERIFY(!fourth.store.task(later)->completed);
        QTRY_COMPARE(fourth.finished, 1);

        // Told to remind only while open, a timer left over does nothing.
        {
            TaskStore store(path, [&] { return clock; });
            store.setSetting("remindWhenClosed", "0");
        }
        Run off(path, clock);
        off.reminders->run(at("19:30"));
        QTRY_COMPARE(off.finished, 1);
        QVERIFY(off.notifier.shown.isEmpty() && off.wake.enabled.isEmpty());
    }

    void theWakeTimerIsSystemds() {
        // Stand-ins for systemd's two commands, which write down what they
        // were asked. The one for systemctl fails when told to.
        QTemporaryDir dir;
        const QString log = dir.filePath("asked.log");
        auto tool = [&](const QString &name, const QString &body) {
            const QString path = dir.filePath(name);
            write(path, QString("#!/bin/sh\necho \"%1 $*\" >> '%2'\n%3\n").arg(name, log, body).toUtf8());
            QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            return path;
        };
        SystemdWakeTimer::Tools tools;
        tools.systemdRun = tool("systemd-run", "[ ! -e '" + dir.filePath("broken") + "' ] || { echo 'no such bus' >&2; exit 1; }");
        tools.systemctl = tool("systemctl", "exit 0");
        tools.unitDir = dir.filePath("units/systemd/user");
        SystemdWakeTimer wake("/opt/my apps/gsd", {"--data", "/home/me/100% mine.sqlite"}, tools);
        QStringList failures;
        connect(&wake, &WakeTimer::failed, this, [&](const QString &reason) { failures << reason; });
        auto asked = [&] {
            const QStringList said = QString::fromUtf8(read(log)).split('\n', Qt::SkipEmptyParts);
            QFile::remove(log);
            return said;
        };

        // Switched on, the unit that plans again after a login is written
        // and enabled. It names the program in full, quoted for systemd.
        wake.setEnabled(true);
        QTRY_VERIFY(!wake.busy());
        QCOMPARE(asked(), QStringList{"systemctl --user enable gsd-reminders.service"});
        const QString unit = QString::fromUtf8(read(wake.unitPath()));
        QCOMPARE(wake.unitPath(), dir.filePath("units/systemd/user/gsd-reminders.service"));
        QVERIFY2(unit.contains("ExecStart=\"/opt/my apps/gsd\" remind \"--data\" \"/home/me/100%% mine.sqlite\"\n"),
                 qPrintable(unit));
        QVERIFY(unit.contains("Type=oneshot") && unit.contains("WantedBy=default.target"));
        // Already there and saying the same, it is left alone.
        wake.setEnabled(true);
        QTRY_VERIFY(!wake.busy());
        QVERIFY(asked().isEmpty());

        // Armed, the timers before are stopped and one is made for the
        // time, to the second, running the program with that time.
        const QDateTime when = QDateTime::fromString("2026-12-24T14:30:00.000Z", Qt::ISODateWithMs);
        wake.arm(when);
        QVERIFY(wake.busy());
        QTRY_VERIFY(!wake.busy());
        QStringList said = asked();
        QCOMPARE(said.size(), 2);
        QCOMPARE(said[0], QString("systemctl --user stop gsd-reminder-*.timer"));
        const QRegularExpression made(
            QString("^systemd-run --user --quiet --collect --unit=gsd-reminder-\\d+ --description=GSD reminder "
                    "--on-calendar=2026-12-24 14:30:00 UTC --timer-property=AccuracySec=1s /opt/my apps/gsd remind "
                    "--due %1 --data /home/me/100% mine.sqlite$")
                .arg(when.toMSecsSinceEpoch()));
        QVERIFY2(made.match(said[1]).hasMatch(), qPrintable(said[1]));
        // The same time again asks for nothing; another replaces it; and
        // none ahead only stops what was armed.
        wake.arm(when);
        QTRY_VERIFY(!wake.busy());
        QVERIFY(asked().isEmpty());
        wake.arm(when.addSecs(60));
        wake.arm(when.addSecs(120));
        QTRY_VERIFY(!wake.busy());
        said = asked();
        QVERIFY2(said.last().contains("--on-calendar=2026-12-24 14:32:00 UTC"), qPrintable(said.join('\n')));
        wake.arm({});
        QTRY_VERIFY(!wake.busy());
        QCOMPARE(asked(), QStringList{"systemctl --user stop gsd-reminder-*.timer"});
        QVERIFY(failures.isEmpty());

        // What systemd says when it will not is passed on.
        write(dir.filePath("broken"), "");
        wake.arm(when);
        QTRY_COMPARE(failures, QStringList{"no such bus"});
        QFile::remove(dir.filePath("broken"));
        asked();

        // Switched off, what is armed is stopped, and the unit is disabled
        // and removed.
        wake.setEnabled(false);
        QTRY_VERIFY(!wake.busy());
        QCOMPARE(asked(), (QStringList{"systemctl --user stop gsd-reminder-*.timer",
                                        "systemctl --user disable gsd-reminders.service"}));
        QVERIFY(!QFile::exists(wake.unitPath()));
        // Off, a time is not armed.
        wake.arm(when.addSecs(300));
        QTRY_VERIFY(!wake.busy());
        QCOMPARE(asked(), QStringList{"systemctl --user stop gsd-reminder-*.timer"});

        // For a file of the user's choosing there is no login unit, only
        // the timers.
        tools.atLogin = false;
        SystemdWakeTimer elsewhere("/usr/bin/gsd", {"--data", "/tmp/try.sqlite"}, tools);
        elsewhere.setEnabled(true);
        elsewhere.arm(when);
        QTRY_VERIFY(!elsewhere.busy());
        said = asked();
        QCOMPARE(said.size(), 2);
        QVERIFY(said[1].endsWith("/usr/bin/gsd remind --due " + QString::number(when.toMSecsSinceEpoch()) + " --data /tmp/try.sqlite"));
        QVERIFY(!QFile::exists(elsewhere.unitPath()));
        elsewhere.setEnabled(false);
        QTRY_VERIFY(!elsewhere.busy());
        QCOMPARE(asked(), QStringList{"systemctl --user stop gsd-reminder-*.timer"});
        tools.atLogin = true;

        // With no systemd at all, it says so.
        tools.systemctl = dir.filePath("nowhere");
        SystemdWakeTimer none("/usr/bin/gsd", {}, tools);
        connect(&none, &WakeTimer::failed, this, [&](const QString &reason) { failures << reason; });
        failures.clear();
        none.setEnabled(true);
        QTRY_COMPARE(failures.size(), 1);
    }

    void howThisDeviceRemindsIsSet() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        RecordingNotifier notifier;
        RecordingWakeTimer wake;
        Backend backend(&store, nullptr, &notifier, &wake);
        int changes = 0;
        connect(&backend, &Backend::reminderSettingsChanged, this, [&] { ++changes; });
        auto at = [](const QString &when) { return QDateTime::fromString(when + ":00.000Z", Qt::ISODateWithMs); };

        // The default is for tasks to come: one that has an offset keeps it.
        QCOMPARE(backend.defaultReminder(), 15);
        QCOMPARE(backend.defaultReminderOffsets(), (QVariantList{15, 30, 60, 120, 1440}));
        QCOMPARE(backend.capture("Before"), QString());
        const QString before = backend.selectedId();
        backend.setDefaultReminder(60);
        QCOMPARE(changes, 1);
        backend.setDefaultReminder(60);
        backend.setDefaultReminder(-5);
        QCOMPARE(changes, 1);
        QCOMPARE(backend.defaultReminder(), 60);
        QCOMPARE(backend.capture("After"), QString());
        const QString after = backend.selectedId();
        QCOMPARE(store.task(before)->notifyBefore, std::optional<int>(15));
        QCOMPARE(store.task(after)->notifyBefore, std::optional<int>(60));
        // A default from elsewhere that is not one of the five is offered too.
        ReminderSettings odd = store.reminderSettings();
        odd.defaultReminder = 45;
        store.setReminderSettings(odd);
        QCOMPARE(backend.defaultReminderOffsets(), (QVariantList{15, 30, 45, 60, 120, 1440}));

        // Quiet hours are two times that read, and differ. What does not
        // read is said, and changes nothing.
        QCOMPARE(backend.quietStart(), QString());
        QVERIFY(backend.setQuietHours("22:00", "soon").contains("24-hour clock"));
        QVERIFY(backend.setQuietHours("25:00", "07:00").contains("24-hour clock"));
        QVERIFY(backend.setQuietHours("22:00", "").contains("24-hour clock"));
        QVERIFY(backend.setQuietHours("08:00", "8:00").contains("different times"));
        QVERIFY(!store.reminderSettings().quietStart.isValid());
        QCOMPARE(backend.setQuietHours(" 22:00", "7:00 "), QString());
        QCOMPARE(backend.quietStart(), QString("22:00"));
        QCOMPARE(backend.quietEnd(), QString("07:00"));
        QCOMPARE(backend.describeQuietHours("22:00", "7:00", "en"),
                 QString("A reminder that falls between %1 and %2 waits until %2.")
                     .arg(QLocale().toString(QTime(22, 0), QLocale::ShortFormat),
                          QLocale().toString(QTime(7, 0), QLocale::ShortFormat)));
        QCOMPARE(backend.describeQuietHours("22:00", "late", "en"), QString());

        // A reminder that falls in them waits for their end, and the timer
        // for the closed app is armed for then. With them off again, it is
        // back at its own time.
        QCOMPARE(saveWith(backend, before, {{"dueDate", "2026-12-24"}, {"dueTime", "23:30"}, {"reminder", 0}}), QString());
        QCOMPARE(wake.armed.last(), at("2026-12-25T07:00"));
        QCOMPARE(backend.setQuietHours("", ""), QString());
        QCOMPARE(backend.quietStart(), QString());
        QCOMPARE(wake.armed.last(), at("2026-12-24T23:30"));
    }

    void aBackupCarriesHowTheDeviceReminds() {
        English english;
        QTemporaryDir dir;
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        AnsweringPicker picker;
        RecordingNotifier notifier;
        Backend backend(&store, &picker, &notifier);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        auto exported = [&] {
            const QString path = dir.filePath("out.json");
            QFile::remove(path);
            picker.answer = QUrl::fromLocalFile(path);
            backend.chooseExport();
            [&] { QTRY_VERIFY(QFile::exists(path) && !backend.busy()); }();
            return QJsonDocument::fromJson(read(path)).object().value("notificationSettings").toObject();
        };

        // What this app has never been told, it writes as the others
        // expect to find it.
        QCOMPARE(backend.setQuietHours("21:30", "06:15"), QString());
        backend.setDefaultReminder(30);
        QJsonObject settings = exported();
        QCOMPARE(settings.value("id").toString(), QString("settings"));
        QCOMPARE(settings.value("enabled"), QJsonValue(true));
        QCOMPARE(settings.value("defaultReminder").toInt(), 30);
        QCOMPARE(settings.value("quietHoursStart").toString(), QString("21:30"));
        QCOMPARE(settings.value("quietHoursEnd").toString(), QString("06:15"));
        QCOMPARE(settings.value("soundEnabled"), QJsonValue(true));
        QCOMPARE(settings.value("permissionAsked"), QJsonValue(false));
        QVERIFY(parseIsoDate(settings.value("updatedAt").toString()).isValid());
        auto archiving = [&] { return QJsonDocument::fromJson(read(dir.filePath("out.json"))).object().value("archiveSettings").toObject(); };
        QCOMPARE(archiving(), (QJsonObject{{"id", "settings"}, {"enabled", false}, {"archiveAfterDays", 30}}));

        // A Merge adds the file's tasks and keeps this device's settings.
        picker.answer = QUrl::fromLocalFile(QFINDTESTDATA("fixtures/cross-platform/web-backup-2.1.0.json"));
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        QVERIFY(backend.pendingImport().value("settings").toBool());
        backend.applyImport(false);
        QCOMPARE(backend.defaultReminder(), 30);
        QCOMPARE(backend.quietStart(), QString("21:30"));
        QVERIFY(!backend.autoArchive());
        QVERIFY(!notices.last().contains("settings were taken"));

        // A Replace takes them: two hours' warning, quiet from ten to seven.
        backend.chooseImport();
        QTRY_VERIFY(!backend.pendingImport().isEmpty());
        int changes = 0;
        connect(&backend, &Backend::reminderSettingsChanged, this, [&] { ++changes; });
        backend.applyImport(true);
        QCOMPARE(changes, 1);
        QVERIFY(notices.last().contains("Its settings were taken too."));
        QVERIFY(notices.last().contains("1 smart view came with them."));
        QCOMPARE(backend.defaultReminder(), 120);
        QCOMPARE(backend.quietStart(), QString("22:00"));
        QCOMPARE(backend.quietEnd(), QString("07:00"));
        QVERIFY(backend.remindersOn());
        // And archiving by itself, after sixty days.
        QVERIFY(backend.autoArchive());
        QCOMPARE(backend.archiveAfterDays(), 60);
        // What the file said that this app has no use for goes back out
        // as it came, and a change made here goes out with it.
        backend.setDefaultReminder(60);
        settings = exported();
        QCOMPARE(settings.value("soundEnabled"), QJsonValue(false));
        QCOMPARE(settings.value("permissionAsked"), QJsonValue(true));
        QCOMPARE(settings.value("defaultReminder").toInt(), 60);
        QCOMPARE(settings.value("quietHoursStart").toString(), QString("22:00"));
        QCOMPARE(archiving(), (QJsonObject{{"id", "settings"}, {"enabled", true}, {"archiveAfterDays", 60}}));
        // With quiet hours off, the record has none.
        QCOMPARE(backend.setQuietHours("", ""), QString());
        QVERIFY(!exported().contains("quietHoursStart"));

        // Settings that do not read are passed over, and the rest of the
        // file is still a backup.
        const QDateTime now = clock;
        for (const QByteArray &bad : {QByteArray("\"yes\""), QByteArray("{\"enabled\":true}"),
                                      QByteArray("{\"enabled\":true,\"defaultReminder\":-10}"),
                                      QByteArray("{\"enabled\":\"on\",\"defaultReminder\":15}")}) {
            const BackupImport file = BackupFile::read("{\"tasks\":[],\"notificationSettings\":" + bad + "}", now);
            QCOMPARE(file.problem, BackupImport::Problem::None);
            QVERIFY2(!file.backup.notificationSettings.has_value(), bad.constData());
        }
        for (const QByteArray &bad : {QByteArray("[]"), QByteArray("{\"enabled\":true}"),
                                      QByteArray("{\"enabled\":true,\"archiveAfterDays\":45}"),
                                      QByteArray("{\"enabled\":1,\"archiveAfterDays\":30}")}) {
            const BackupImport file = BackupFile::read("{\"tasks\":[],\"archiveSettings\":" + bad + "}", now);
            QCOMPARE(file.problem, BackupImport::Problem::None);
            QVERIFY2(!file.backup.archiveSettings.has_value(), bad.constData());
        }
        // Quiet hours that do not read come in as off, as elsewhere.
        const BackupImport odd = BackupFile::read(
            "{\"tasks\":[],\"notificationSettings\":{\"enabled\":false,\"defaultReminder\":5,"
            "\"quietHoursStart\":\"late\",\"quietHoursEnd\":\"07:00\"}}", now);
        QVERIFY(odd.backup.notificationSettings.has_value());
        QVERIFY(store.importBackup(odd, true).refused == false);
        QVERIFY(!store.reminderSettings().enabled);
        QCOMPARE(store.reminderSettings().defaultReminder, 5);
        QVERIFY(!store.reminderSettings().quietStart.isValid());
    }

    void completedTasksGoToTheArchiveByThemselves() {
        English english;
        QTemporaryDir dir;
        const QString path = dir.filePath("tasks.sqlite");
        QDateTime clock = QDateTime::fromString("2026-10-01T12:00:00.000Z", Qt::ISODateWithMs);
        auto on = [&](const QString &day) { clock = QDateTime::fromString(day + "T12:00:00.000Z", Qt::ISODateWithMs); };
        QString old, recent, saved, open;
        {
            TaskStore store(path, [&] { return clock; });
            store.setTimeZone(QTimeZone::UTC);
            Backend backend(&store);
            QStringList notices;
            connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
            auto *archive = qobject_cast<ShelfModel *>(backend.archived());
            QVERIFY(archive);

            // Off to begin with, at thirty days, as in the other apps.
            QVERIFY(!backend.autoArchive());
            QCOMPARE(backend.archiveAfterDays(), 30);

            // One task completed long ago, one lately, one long ago and
            // saved for later, and one still to do.
            auto add = [&](const QString &title, const QString &completedOn) {
                [&] { QCOMPARE(backend.capture(title), QString()); }();
                const QString id = backend.selectedId();
                if (!completedOn.isEmpty()) {
                    on(completedOn);
                    backend.toggleCompleted(id);
                }
                return id;
            };
            old = add("Old", "2026-10-01");
            saved = add("Saved", "2026-10-01");
            recent = add("Recent", "2026-11-20");
            open = add("Open", "");
            Task later = *store.task(saved);
            later.savedAt = clock;
            QVERIFY(store.update(later));
            on("2026-11-25");
            backend.checkDay();
            QCOMPARE(archive->count(), 0);
            QVERIFY(store.dueForArchive().isEmpty());

            // The days can be picked first. Turned on, what has waited that
            // long goes at once, as one step that can be taken back.
            int changes = 0;
            connect(&backend, &Backend::archiveSettingsChanged, this, [&] { ++changes; });
            backend.setArchiveAfterDays(45);
            QCOMPARE(changes, 0);
            backend.setArchiveAfterDays(60);
            QCOMPARE(changes, 1);
            QCOMPARE(archive->count(), 0);
            backend.setAutoArchive(true);
            QCOMPARE(changes, 2);
            QCOMPARE(archive->count(), 0); // 55 days is not yet 60
            backend.setArchiveAfterDays(30);
            QCOMPARE(archive->count(), 1);
            QCOMPARE(archive->idAt(0), old);
            QCOMPARE(notices.last(), QString("1 completed task archived. Ctrl+Z brings it back."));
            QVERIFY(store.task(saved) && store.task(recent) && store.task(open));
            backend.undo();
            QCOMPARE(archive->count(), 0);
            QVERIFY(store.task(old)->completed);

            // It stays until a new day looks again: exactly thirty days is
            // not yet longer ago, a moment more is.
            backend.checkDay();
            QCOMPARE(archive->count(), 0);
            on("2026-11-26");
            backend.checkDay();
            QCOMPARE(archive->count(), 1);
            QVERIFY(notices.last().contains("Ctrl+Z"));
            on("2026-12-20");
            backend.checkDay();
            QCOMPARE(archive->count(), 1);
            QVERIFY(store.task(recent));
            clock = clock.addSecs(1);
            QCOMPARE(store.dueForArchive(), QStringList{recent});

            // The setting is kept as the record a backup carries.
            const QJsonObject kept = QJsonDocument::fromJson(store.setting("archiveSettings").toUtf8()).object();
            QCOMPARE(kept.value("id").toString(), QString("settings"));
            QCOMPARE(kept.value("enabled"), QJsonValue(true));
            QCOMPARE(kept.value("archiveAfterDays").toInt(), 30);
        }

        // What came due while the app was closed goes when it starts, and
        // the window is told once it is up. That is no step to take back.
        on("2026-12-25");
        TaskStore store(path, [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        QVERIFY(store.archiveSettings().enabled);
        Backend backend(&store);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        QVERIFY(!store.task(recent));
        QCOMPARE(store.archived().size(), 2);
        QVERIFY(!backend.canUndo());
        QTRY_COMPARE(notices.size(), 1);
        QCOMPARE(notices.last(), QString("1 completed task moved to the archive."));
        // One brought back from the archive stays for the day.
        backend.restoreArchived(recent);
        backend.checkDay();
        QVERIFY(store.task(recent));
        // Off, nothing more goes.
        backend.setAutoArchive(false);
        on("2026-12-26");
        backend.checkDay();
        QVERIFY(store.task(recent) && store.task(saved) && store.task(open));
    }

    void aTaskWaitsForItsBlockers() {
        auto task = [](const QString &id, const QStringList &dependencies, bool completed = false) {
            Task made;
            made.id = id;
            made.title = id;
            made.dependencies = dependencies;
            made.completed = completed;
            return made;
        };
        // c waits for b, b for a; d waits for a task that is done, for one
        // that is gone, and for a.
        const QList<Task> tasks{task("a", {}), task("b", {"a"}), task("c", {"b"}), task("done", {}, true),
                                task("d", {"done", "gone", "a"}), task("alone", {})};

        // No task waits for itself, nor for one that waits for it, however
        // far along the chain.
        QVERIFY(DependencyGraph::wouldCreateCycle(tasks, "a", "a"));
        QVERIFY(DependencyGraph::wouldCreateCycle(tasks, "a", "b"));
        QVERIFY(DependencyGraph::wouldCreateCycle(tasks, "a", "c"));
        QVERIFY(!DependencyGraph::wouldCreateCycle(tasks, "c", "a"));
        QVERIFY(!DependencyGraph::wouldCreateCycle(tasks, "a", "alone"));
        QVERIFY(!DependencyGraph::wouldCreateCycle(tasks, "alone", "c"));
        QVERIFY(!DependencyGraph::wouldCreateCycle(tasks, "a", "gone"));
        // A circle that is already in the data, as a backup may bring, is
        // walked once and not for ever.
        const QList<Task> circle{task("x", {"y"}), task("y", {"x"}), task("z", {})};
        QVERIFY(!DependencyGraph::wouldCreateCycle(circle, "z", "x"));
        QVERIFY(DependencyGraph::wouldCreateCycle(circle, "x", "y"));

        auto ids = [](const QList<Task> &list) {
            QStringList found;
            for (const Task &each : list)
                found << each.id;
            return found;
        };
        // Only a blocker that is here and still to do holds a task up.
        QCOMPARE(ids(DependencyGraph::uncompletedBlockers(tasks, tasks[4])), QStringList{"a"});
        QCOMPARE(ids(DependencyGraph::uncompletedBlockers(tasks, tasks[0])), QStringList());
        QCOMPARE(ids(DependencyGraph::blocking(tasks, tasks[0])), (QStringList{"b", "d"}));
        QCOMPARE(ids(DependencyGraph::blocking(tasks, tasks[5])), QStringList());

        const DependencyGraph::Counts counts = DependencyGraph::counts(tasks);
        QCOMPARE(counts.blockedBy.value("d"), 1);
        QCOMPARE(counts.blockedBy.value("c"), 1);
        QCOMPARE(counts.blockedBy.value("a"), 0);
        QCOMPARE(counts.blocking.value("a"), 2);
        QCOMPARE(counts.blocking.value("done"), 1);
        QVERIFY(!counts.blocking.contains("gone"));
    }

    void blockersArePickedInTheEditor() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T16:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        store.setTimeZone(QTimeZone::UTC);
        Backend backend(&store);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        auto add = [&](const QString &title) {
            [&] { QCOMPARE(backend.capture(title), QString()); }();
            return backend.selectedId();
        };
        const QString draft = add("Write the draft !!");
        const QString review = add("Review the draft !!");
        const QString send = add("Send it out !!");
        auto shown = [&](const QString &id, int role) {
            auto *list = qobject_cast<TaskListModel *>(backend.quadrants().at(0));
            return list->data(list->index(list->indexOf(id)), role).toInt();
        };
        auto blockerIds = [&](const QString &id) {
            QStringList found;
            for (const QVariant &blocker : backend.task(id).value("blockers").toList())
                found << blocker.toMap().value("id").toString();
            return found;
        };

        // The picker finds tasks by what is typed, never the task itself
        // nor one already picked, and nothing before anything is typed.
        QVERIFY(backend.blockerChoices(review, {}, " ").isEmpty());
        QVariantList choices = backend.blockerChoices(review, {}, "DRAFT");
        QCOMPARE(choices.size(), 1);
        QCOMPARE(choices[0].toMap().value("id").toString(), draft);
        QVERIFY(!choices[0].toMap().value("cycle").toBool());
        QVERIFY(backend.blockerChoices(review, {draft}, "draft").isEmpty());

        // Review waits for the draft, and sending for the review.
        QCOMPARE(saveWith(backend, review, {{"blockers", QStringList{draft}}}), QString());
        QCOMPARE(saveWith(backend, send, {{"blockers", QStringList{review}}}), QString());
        QCOMPARE(store.task(review)->dependencies, QStringList{draft});
        QCOMPARE(blockerIds(review), QStringList{draft});
        QCOMPARE(backend.task(draft).value("blocking").toStringList(), QStringList{"Review the draft"});
        QCOMPARE(shown(review, TaskListModel::BlockedByRole), 1);
        QCOMPARE(shown(review, TaskListModel::BlockingRole), 1);
        QCOMPARE(shown(draft, TaskListModel::BlockedByRole), 0);
        QCOMPARE(shown(draft, TaskListModel::BlockingRole), 1);

        // The draft cannot wait for what waits for it. The picker shows
        // such a task as one that cannot be picked, and a save refuses it.
        choices = backend.blockerChoices(draft, {}, "it");
        QCOMPARE(choices.size(), 1);
        QCOMPARE(choices[0].toMap().value("id").toString(), send);
        QVERIFY(choices[0].toMap().value("cycle").toBool());
        QVERIFY(saveWith(backend, draft, {{"blockers", QStringList{send}}}).contains("waits for this task"));
        QVERIFY(saveWith(backend, draft, {{"blockers", QStringList{draft}}}).contains("waits for this task"));
        QVERIFY(saveWith(backend, draft, {{"blockers", QStringList{"no-such-task"}}}).contains("no longer here"));
        QVERIFY(store.task(draft)->dependencies.isEmpty());

        // A save that changes something else keeps the blockers, and so
        // does a draft that says nothing of them.
        QCOMPARE(saveWith(backend, review, {{"title", "Review it twice"}}), QString());
        QCOMPARE(store.task(review)->dependencies, QStringList{draft});
        QVariantMap bare = backend.task(review);
        bare.remove("blockers");
        QCOMPARE(backend.save(review, bare), QString());
        QCOMPARE(store.task(review)->dependencies, QStringList{draft});

        // A completed blocker holds nothing up, and is offered last.
        backend.toggleCompleted(draft);
        QCOMPARE(shown(review, TaskListModel::BlockedByRole), 0);
        QCOMPARE(shown(send, TaskListModel::BlockedByRole), 1);
        choices = backend.blockerChoices(send, {}, "t");
        QCOMPARE(choices.last().toMap().value("id").toString(), draft);
        QVERIFY(choices.last().toMap().value("completed").toBool());
        backend.toggleCompleted(draft);

        // Deleting a task frees the ones that waited for it, and taking
        // the delete back has them wait again: one step.
        backend.remove(review);
        QVERIFY(!store.task(review));
        QVERIFY(store.task(send)->dependencies.isEmpty());
        QCOMPARE(shown(send, TaskListModel::BlockedByRole), 0);
        QCOMPARE(shown(draft, TaskListModel::BlockingRole), 0);
        backend.undo();
        QCOMPARE(store.task(send)->dependencies, QStringList{review});
        QCOMPARE(store.task(review)->dependencies, QStringList{draft});
        QCOMPARE(backend.selectedId(), review);
        backend.redo();
        QVERIFY(!store.task(review) && store.task(send)->dependencies.isEmpty());
        backend.undo();

        // A blocker that was archived is not shown, and is not lost by a
        // save either: restored, it is a blocker again.
        backend.toggleCompleted(draft);
        backend.archive(draft);
        QVERIFY(blockerIds(review).isEmpty());
        QCOMPARE(saveWith(backend, review, {{"blockers", QStringList{}}, {"note", "Twice"}}), QString());
        QCOMPARE(store.task(review)->dependencies, QStringList{draft});
        backend.restoreArchived(draft);
        QCOMPARE(blockerIds(review), QStringList{draft});
        // Taken off in the editor, it is gone.
        QCOMPARE(saveWith(backend, review, {{"blockers", QStringList{}}}), QString());
        QVERIFY(store.task(review)->dependencies.isEmpty());

        // Fifty at most.
        QStringList many;
        for (int i = 0; i < 51; ++i)
            many << add(QString("Step %1").arg(i));
        QVERIFY(saveWith(backend, send, {{"blockers", many}}).contains("50 others at most"));
        many.removeLast();
        QCOMPARE(saveWith(backend, send, {{"blockers", many}}), QString());
        QCOMPARE(store.task(send)->dependencies.size(), 50);
        QCOMPARE(backend.blockerChoices(review, {}, "step").size(), 6);
    }

    void timeIsTrackedInWholeMinutes() {
        const QDateTime start = QDateTime::fromString("2026-12-24T09:00:00.000Z", Qt::ISODateWithMs);
        Task task;
        task.id = "t";
        task.title = "Timed";

        // Starting adds an entry with no end, and a task has one timer.
        QVERIFY(!TimeTracking::runningSince(task));
        QVERIFY(!TimeTracking::stop(task, start));
        const auto started = TimeTracking::start(task, start);
        QVERIFY(started);
        QCOMPARE(started->timeEntries.size(), 1);
        QCOMPARE(started->timeEntries[0].id.size(), 8);
        QCOMPARE(TimeTracking::runningSince(*started), std::optional<QDateTime>(start));
        QVERIFY(!TimeTracking::start(*started, start.addSecs(5)));
        // While it runs it counts for nothing.
        QCOMPARE(TimeTracking::spent(*started), 0);

        // Each entry is rounded down to whole minutes, then they are added:
        // 119 seconds are one minute, and two of 90 seconds are two.
        auto run = [](Task from, const QDateTime &at, int seconds) {
            return *TimeTracking::stop(*TimeTracking::start(from, at), at.addSecs(seconds));
        };
        QCOMPARE(TimeTracking::spent(run(task, start, 59)), 0);
        QCOMPARE(TimeTracking::spent(run(task, start, 60)), 1);
        QCOMPARE(TimeTracking::spent(run(task, start, 119)), 1);
        const Task twice = run(run(task, start, 90), start.addSecs(600), 90);
        QCOMPARE(twice.timeEntries.size(), 2);
        QCOMPARE(TimeTracking::spent(twice), 2);
        QVERIFY(!TimeTracking::runningSince(twice));
        // A clock set back while it ran leaves an entry of no length, not
        // one that ends before it starts.
        const Task back = *TimeTracking::stop(*started, start.addSecs(-3600));
        QCOMPARE(back.timeEntries[0].endedAt, start);
        QCOMPARE(TimeTracking::spent(back), 0);

        // Said as the other apps say it.
        English english;
        TaskStore store(":memory:");
        Backend backend(&store);
        QCOMPARE(backend.formatMinutes(0), QString("< 1m"));
        QCOMPARE(backend.formatMinutes(1), QString("1m"));
        QCOMPARE(backend.formatMinutes(59), QString("59m"));
        QCOMPARE(backend.formatMinutes(60), QString("1h"));
        QCOMPARE(backend.formatMinutes(125), QString("2h 5m"));
        QCOMPARE(backend.formatMinutes(10080), QString("168h"));
    }

    void aTasksTimerIsStartedAndStopped() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T09:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        store.setTimeZone(QTimeZone::UTC);
        Backend backend(&store);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        QCOMPARE(backend.capture("Draft the report !!"), QString());
        const QString id = backend.selectedId();
        auto shown = [&](int role) {
            auto *list = qobject_cast<TaskListModel *>(backend.quadrants().at(0));
            return list->data(list->index(list->indexOf(id)), role);
        };

        // Started, the row counts from then and the window has a clock to tick.
        QCOMPARE(backend.runningTimers(), 0);
        backend.toggleTimer(id);
        QCOMPARE(backend.runningTimers(), 1);
        QCOMPARE(shown(TaskListModel::RunningSinceRole).toDouble(), double(clock.toMSecsSinceEpoch()));
        QCOMPARE(shown(TaskListModel::TimeSpentRole).toInt(), 0);
        QVERIFY(notices.last().startsWith("Timer started for \"Draft the report\""));
        QCOMPARE(backend.now(), double(clock.toMSecsSinceEpoch()));
        QVERIFY(backend.task(id).value("timed").toBool());

        // Stopped 25 and a half minutes on, it came to 25.
        clock = clock.addSecs(25 * 60 + 30);
        backend.toggleTimer(id);
        QCOMPARE(backend.runningTimers(), 0);
        QCOMPARE(shown(TaskListModel::RunningSinceRole).toDouble(), 0.0);
        QCOMPARE(shown(TaskListModel::TimeSpentRole).toInt(), 25);
        QCOMPARE(notices.last(), QString("Timer stopped for \"Draft the report\": 25m this time, 25m in all."));
        QCOMPARE(backend.task(id).value("tracked").toInt(), 25);
        // It is kept as an entry with both ends, and the total is written
        // beside the entries as the other apps write it.
        const QJsonObject written = store.task(id)->toJson();
        QCOMPARE(written.value("timeSpent").toInt(), 25);
        const QJsonObject entry = written.value("timeEntries").toArray().at(0).toObject();
        QCOMPARE(entry.value("startedAt").toString(), QString("2026-12-24T09:00:00.000Z"));
        QCOMPARE(entry.value("endedAt").toString(), QString("2026-12-24T09:25:30.000Z"));

        // Both can be taken back: the stop, so that it runs on, and the start.
        backend.undo();
        QCOMPARE(backend.runningTimers(), 1);
        backend.undo();
        QVERIFY(store.task(id)->timeEntries.isEmpty());
        backend.redo();
        backend.redo();
        QCOMPARE(TimeTracking::spent(*store.task(id)), 25);

        // A second run adds to the first.
        clock = clock.addSecs(3600);
        backend.toggleTimer(id);
        clock = clock.addSecs(40 * 60);
        backend.toggleTimer(id);
        QCOMPARE(notices.last(), QString("Timer stopped for \"Draft the report\": 40m this time, 1h 5m in all."));

        // Completing a task stops its timer, and a completed task is not timed.
        backend.toggleTimer(id);
        clock = clock.addSecs(10 * 60);
        backend.toggleCompleted(id);
        QCOMPARE(backend.runningTimers(), 0);
        QCOMPARE(TimeTracking::spent(*store.task(id)), 75);
        backend.toggleTimer(id);
        QVERIFY(notices.last().contains("completed task is not timed"));
        QCOMPARE(store.task(id)->timeEntries.size(), 3);
        // Taking the completion back has it running again, as it was.
        backend.undo();
        QCOMPARE(backend.runningTimers(), 1);
        backend.toggleTimer(id);

        // A task that repeats starts its next round with no time on it.
        QCOMPARE(saveWith(backend, id, {{"dueDate", "2026-12-24"}, {"recurrence", "daily"}}), QString());
        backend.toggleCompleted(id);
        const QString next = backend.selectedId() == id ? QString() : backend.selectedId();
        for (const Task &task : store.tasks())
            if (task.id != id) {
                QVERIFY(task.timeEntries.isEmpty());
                QCOMPARE(task.title, QString("Draft the report"));
            }
        Q_UNUSED(next);
        QCOMPARE(store.tasks().size(), 2);

        // With nothing selected there is nothing to time, and it says so.
        backend.toggleTimer(QString());
        QVERIFY(notices.last().contains("Select a task"));
    }

    void aSmartViewAsksWhatItsCriteriaSay() {
        // Thursday the 24th at noon, in a zone west of Greenwich.
        const QTimeZone zone("America/Chicago");
        const QDateTime now = QDateTime::fromString("2026-12-24T18:00:00.000Z", Qt::ISODateWithMs);
        auto at = [](const char *iso) { return QDateTime::fromString(QLatin1String(iso), Qt::ISODateWithMs); };
        auto task = [&](const QString &id, bool urgent, bool important) {
            Task made;
            made.id = id;
            made.title = id;
            made.urgent = urgent;
            made.important = important;
            made.createdAt = made.updatedAt = at("2026-12-01T12:00:00.000Z");
            return made;
        };
        Task late = task("late", true, true);
        late.dueDate = at("2026-12-23T18:00:00.000Z");
        late.tags = {"work", "q4"};
        Task today = task("today", true, true);
        // Half past eleven at night in Chicago is already tomorrow in UTC.
        today.dueDate = at("2026-12-25T05:30:00.000Z");
        today.recurrence = "weekly";
        Task soon = task("soon", false, true);
        soon.dueDate = at("2026-12-30T18:00:00.000Z");
        soon.dependencies = {"late"};
        Task nextWeek = task("nextWeek", false, true);
        nextWeek.dueDate = at("2026-12-31T18:00:00.000Z");
        Task fresh = task("fresh", false, false);
        fresh.createdAt = at("2026-12-20T12:00:00.000Z");
        fresh.description = "Call the Printer";
        fresh.subtasks = {Subtask{"s1", "Proof the cover", false}};
        Task won = task("won", true, false);
        won.completed = true;
        won.completedAt = at("2026-12-22T12:00:00.000Z");
        won.dueDate = at("2026-12-20T12:00:00.000Z");
        Task longAgo = task("longAgo", true, false);
        longAgo.completed = true;
        longAgo.completedAt = at("2026-11-01T12:00:00.000Z");
        Task shelved = task("shelved", true, true);
        shelved.savedAt = at("2026-12-10T12:00:00.000Z");
        Task waits = task("waits", false, true);
        waits.dependencies = {"shelved", "won", "gone"};
        const QList<Task> all{late, today, soon, nextWeek, fresh, won, longAgo, shelved, waits};

        auto found = [&](const FilterCriteria &criteria) {
            QStringList ids;
            for (const Task &listed : SmartViews::list(criteria, all, now, zone))
                ids << listed.id;
            return ids;
        };
        auto builtIn = [&](const char *id) {
            for (const SmartView &view : SmartViews::builtIns())
                if (view.id == QLatin1String(id))
                    return view.criteria;
            return FilterCriteria();
        };

        // Nothing asked: everything, but for what is saved for later. Dated
        // tasks come first, soonest first; undated ones by when they were
        // made, newest first.
        QCOMPARE(found({}), (QStringList{"won", "late", "today", "soon", "nextWeek", "fresh", "longAgo", "waits"}));

        // The nine that are always there, by the ids every app has.
        QCOMPARE(SmartViews::builtIns().size(), 9);
        QCOMPARE(found(builtIn("today-focus")), (QStringList{"late", "today"}));
        // The week is today and the six days after, by the local day.
        QCOMPARE(found(builtIn("this-week")), (QStringList{"today", "soon"}));
        QCOMPARE(found(builtIn("overdue")), QStringList{"late"});
        QCOMPARE(found(builtIn("no-deadline")), (QStringList{"fresh", "waits"}));
        QCOMPARE(found(builtIn("recently-added")), QStringList{"fresh"});
        QCOMPARE(found(builtIn("weeks-wins")), QStringList{"won"});
        // Completed ones by when they were completed, newest first.
        QCOMPARE(found(builtIn("all-completed")), (QStringList{"won", "longAgo"}));
        QCOMPARE(found(builtIn("recurring")), QStringList{"today"});
        // A blocker that is done or gone does not hold a task; one that is
        // saved for later still does.
        QCOMPARE(found(builtIn("ready-to-work")), (QStringList{"late", "today", "nextWeek", "fresh"}));

        // Everything that is asked must hold.
        FilterCriteria criteria;
        criteria.tags = {"work", "q4"};
        QCOMPARE(found(criteria), QStringList{"late"});
        criteria.tags = {"work", "home"};
        QCOMPARE(found(criteria), QStringList());
        criteria = {};
        criteria.quadrants = {"urgent-not-important", "not-urgent-not-important"};
        criteria.status = FilterCriteria::Status::Active;
        QCOMPARE(found(criteria), QStringList{"fresh"});
        criteria = {};
        criteria.dueToday = true;
        QCOMPARE(found(criteria), QStringList{"today"});
        criteria = {};
        criteria.recurrence = {"none"};
        criteria.overdue = true;
        QCOMPARE(found(criteria), QStringList{"late"});
        // A range of due dates takes both of its ends.
        criteria = {};
        criteria.dueFrom = at("2026-12-23T18:00:00.000Z");
        criteria.dueUntil = at("2026-12-30T18:00:00.000Z");
        QCOMPARE(found(criteria), (QStringList{"late", "today", "soon"}));

        // The text is one piece, trimmed, in any case, looked for in the
        // title, the note, the tags and the subtasks; spaces alone ask nothing.
        criteria = {};
        criteria.searchQuery = "  the PRINTER ";
        QCOMPARE(found(criteria), QStringList{"fresh"});
        criteria.searchQuery = "proof";
        QCOMPARE(found(criteria), QStringList{"fresh"});
        criteria.searchQuery = "q4";
        QCOMPARE(found(criteria), QStringList{"late"});
        criteria.searchQuery = "printer call";
        QCOMPARE(found(criteria), QStringList());
        criteria.searchQuery = "   ";
        QCOMPARE(found(criteria).size(), 8);

        // Criteria go out and come back as the other apps write them.
        criteria = builtIn("recurring");
        criteria.tags = {"work"};
        criteria.dueFrom = at("2026-12-23T18:00:00.000Z");
        criteria.searchQuery = "deck";
        const FilterCriteria back = FilterCriteria::fromJson(criteria.toJson());
        QCOMPARE(back.toJson(), criteria.toJson());
        QCOMPARE(back.recurrence, (QStringList{"daily", "weekly", "monthly"}));
        QCOMPARE(criteria.toJson().value("status").toString(), QString("active"));
        QCOMPARE(criteria.toJson().value("dueDateRange").toObject().value("start").toString(),
                 QString("2026-12-23T18:00:00.000Z"));
    }

    void aBackupCarriesSmartViews() {
        auto view = [](const QString &id, const QString &name) {
            return QJsonObject{{"id", id},
                               {"name", name},
                               {"icon", "star"},
                               {"criteria", QJsonObject{{"status", "active"}, {"tags", QJsonArray{"work"}}}},
                               {"isBuiltIn", false},
                               {"createdAt", "2026-07-01T09:00:00.000Z"},
                               {"updatedAt", "2026-07-15T09:00:00.000Z"}};
        };
        auto with = [](QJsonObject row, const QString &key, const QJsonValue &value) {
            row[key] = value;
            return row;
        };
        auto criteria = [&](const QString &key, const QJsonValue &value) {
            return with(view("x", "X"), "criteria", QJsonObject{{key, value}});
        };
        QJsonArray manyTags;
        for (int i = 0; i < 201; ++i)
            manyTags << QString("tag%1").arg(i);
        // One good view, and every way a view is passed over: built in, or
        // with a built-in's id, no name, a name or an id or an icon too
        // long, criteria past their limits, the same id twice, not a view.
        QJsonArray rows{view("mine", "Work to do"),
                        with(view("b", "B"), "isBuiltIn", true),
                        view("overdue", "Mine now"),
                        view("n", ""),
                        view("l", QString(81, 'n')),
                        view(QString(129, 'i'), "Long id"),
                        with(view("i", "I"), "icon", QString(65, 'i')),
                        criteria("searchQuery", QString(601, 'q')),
                        criteria("tags", manyTags),
                        criteria("tags", QJsonArray{QString(31, 't')}),
                        criteria("quadrants", QJsonArray{"a", "b", "c", "d", "e"}),
                        criteria("recurrence", QJsonArray{"a", "b", "c", "d", "e"}),
                        view("mine", "Twice"),
                        QJsonValue("nothing")};
        QJsonObject root{{"version", "2.2.0"},
                         {"tasks", QJsonArray()},
                         {"smartViews", rows},
                         {"appPreferences",
                          QJsonObject{{"id", "preferences"},
                                      {"pinnedSmartViewIds", QJsonArray{"mine", "overdue", "mine", 7, "a", "b", "c", "d"}}}}};
        const BackupImport file = BackupFile::read(QJsonDocument(root).toJson(), importTime);
        QCOMPARE(file.problem, BackupImport::Problem::None);
        QCOMPARE(file.backup.smartViews->size(), 1);
        QCOMPARE(file.backup.smartViews->first().name, QString("Work to do"));
        QCOMPARE(file.skippedRows, 13);
        // Five pins at most, the rest cut and not refused.
        QCOMPARE(*file.backup.pinnedViews, (QStringList{"mine", "overdue", "a", "b", "c"}));
        // A name of 80 is the longest a backup brings.
        QVERIFY(SmartViews::read(view("l", QString(80, 'n'))).has_value());

        // No key at all is not the same as none.
        const BackupImport bare = BackupFile::read("{\"tasks\":[]}", importTime);
        QVERIFY(!bare.backup.smartViews.has_value());
        QVERIFY(!bare.backup.pinnedViews.has_value());
        const BackupImport none = BackupFile::read("{\"tasks\":[],\"smartViews\":[]}", importTime);
        QVERIFY(none.backup.smartViews.has_value() && none.backup.smartViews->isEmpty());

        QDateTime clock = importTime;
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        // Whether the import went through.
        auto taken = [&](const BackupImport &from, bool replace) {
            bool applied = false;
            store.importBackup(from, replace, &applied);
            return applied;
        };
        SmartView own = *SmartViews::read(view("own", "Kept"));
        QVERIFY(store.putView(own));
        store.setPinnedViews({"own", "recurring"});

        // A Merge takes the file's views, each by its id, and leaves which
        // are pinned alone.
        QVERIFY(taken(file, false));
        QCOMPARE(store.customViews().size(), 2);
        QCOMPARE(store.pinnedViews(), (QStringList{"own", "recurring"}));
        SmartView changed = *SmartViews::read(view("own", "Renamed"));
        BackupImport again = file;
        again.backup.smartViews = QList<SmartView>{changed};
        QVERIFY(taken(again, false));
        QCOMPARE(store.customViews().size(), 2);
        QCOMPARE(store.customViews().first().name, QString("Renamed"));
        // A file with no views in it leaves them as they are, in a Replace too.
        QVERIFY(taken(bare, true));
        QCOMPARE(store.customViews().size(), 2);
        QCOMPARE(store.pinnedViews(), (QStringList{"own", "recurring"}));

        // What goes out: only custom views, oldest first, then by id, with
        // what else each came with, and the pins.
        own.id = "older";
        own.createdAt = QDateTime::fromString("2026-01-01T09:00:00.000Z", Qt::ISODateWithMs);
        own.rest["description"] = "As the web has it";
        QVERIFY(store.putView(own));
        const QJsonObject written = QJsonDocument::fromJson(BackupFile::write(store.backup(), importTime)).object();
        const QJsonArray out = written.value("smartViews").toArray();
        QCOMPARE(out.size(), 3);
        QCOMPARE(out.at(0).toObject().value("id").toString(), QString("older"));
        QCOMPARE(out.at(0).toObject().value("description").toString(), QString("As the web has it"));
        QCOMPARE(out.at(1).toObject().value("id").toString(), QString("mine"));
        QCOMPARE(out.at(2).toObject().value("id").toString(), QString("own"));
        QCOMPARE(out.at(1).toObject().value("isBuiltIn").toBool(true), false);
        const QJsonObject preferences = written.value("appPreferences").toObject();
        QCOMPARE(preferences.value("id").toString(), QString("preferences"));
        QCOMPARE(preferences.value("pinnedSmartViewIds").toArray(), (QJsonArray{"own", "recurring"}));
        QCOMPARE(preferences.value("maxPinnedViews").toInt(), 5);

        // A Replace has the file's views and its pins, and a pin whose
        // view is gone goes with it. (One with nothing to bring but rows
        // that did not read is refused, so this file is the clean one.)
        BackupImport clean = file;
        clean.skippedRows = 0;
        QVERIFY(!taken(file, true));
        QVERIFY(taken(clean, true));
        QCOMPARE(store.customViews().size(), 1);
        QCOMPARE(store.customViews().first().id, QString("mine"));
        QCOMPARE(store.pinnedViews(), (QStringList{"mine", "overdue"}));
        QVERIFY(taken(none, true));
        QVERIFY(store.customViews().isEmpty());
        QCOMPARE(store.pinnedViews(), QStringList{"overdue"});

        // A hundred of one's own at most.
        for (int i = 0; i < 100; ++i)
            QVERIFY(store.putView(*SmartViews::read(view(QString("v%1").arg(i), "V"))));
        QVERIFY(!store.putView(*SmartViews::read(view("v100", "V"))));
        // Removing one unpins it.
        store.setPinnedViews({"v1", "v2", "v3", "v4", "v5", "v6"});
        QCOMPARE(store.pinnedViews().size(), 5);
        QVERIFY(store.removeView("v2"));
        QCOMPARE(store.pinnedViews(), (QStringList{"v1", "v3", "v4", "v5"}));
        QVERIFY(!store.removeView("overdue"));
    }

    void smartViewsAreOpenedPinnedAndMade() {
        English english;
        QDateTime clock = QDateTime::fromString("2026-12-24T18:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        store.setTimeZone(QTimeZone::UTC);
        Backend backend(&store);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &text) { notices << text; });
        QCOMPARE(backend.capture("Ship the deck !! #work"), QString());
        const QString deck = backend.selectedId();
        QCOMPARE(backend.capture("Book the room ! #work"), QString());
        const QString room = backend.selectedId();
        QCOMPARE(backend.capture("Tidy the desk"), QString());
        const QString desk = backend.selectedId();
        QVERIFY(saveWith(backend, room, {{"dueDate", "2026-12-20"}}).isEmpty());

        auto row = [&](const QString &id) {
            const QVariantList views = backend.views();
            for (const QVariant &view : views)
                if (view.toMap().value("id").toString() == id)
                    return view.toMap();
            return QVariantMap();
        };
        auto order = [&] {
            QStringList ids;
            const QVariantList views = backend.views();
            for (const QVariant &view : views)
                ids << view.toMap().value("id").toString();
            return ids;
        };
        auto listed = [&] {
            QStringList ids;
            auto *list = qobject_cast<TaskListModel *>(backend.viewTasks());
            for (const Task &task : list->tasks())
                ids << task.id;
            return ids;
        };

        // The nine built-in views, each with how many tasks it shows.
        QCOMPARE(backend.views().size(), 9);
        QCOMPARE(order().first(), QString("today-focus"));
        QCOMPARE(row("today-focus").value("count").toInt(), 1);
        QCOMPARE(row("overdue").value("count").toInt(), 1);
        QCOMPARE(row("no-deadline").value("count").toInt(), 2);
        QVERIFY(row("overdue").value("builtIn").toBool());

        // Opened, a view lists its tasks and the selection keeps to them.
        backend.setViewId("no-deadline");
        QCOMPARE(backend.viewName(), QString("No Deadline"));
        QCOMPARE(listed(), (QStringList{desk, deck}));
        QCOMPARE(backend.selectedId(), desk);
        backend.moveInView(1);
        QCOMPARE(backend.selectedId(), deck);
        backend.moveInView(1);
        QCOMPARE(backend.selectedId(), deck);
        // A task that no longer matches leaves the list, and the selection
        // lands on the one beside it. Undone, it is back.
        backend.toggleCompleted(deck);
        QCOMPARE(listed(), QStringList{desk});
        QCOMPARE(backend.selectedId(), desk);
        backend.undo();
        QCOMPARE(listed(), (QStringList{desk, deck}));
        // A view that is not there opens nothing.
        backend.setViewId("nowhere");
        QCOMPARE(backend.viewId(), QString());
        QVERIFY(listed().isEmpty());

        // Pinned views come first, in the order they were pinned; five at most.
        backend.togglePin("overdue");
        backend.togglePin("ready-to-work");
        QCOMPARE(order().mid(0, 3), (QStringList{"overdue", "ready-to-work", "today-focus"}));
        QVERIFY(row("overdue").value("pinned").toBool());
        backend.togglePin("overdue");
        QCOMPARE(order().mid(0, 2), (QStringList{"ready-to-work", "today-focus"}));
        for (const char *id : {"today-focus", "this-week", "overdue", "no-deadline"})
            backend.togglePin(id);
        QVERIFY(notices.isEmpty());
        backend.togglePin("recurring");
        QCOMPARE(notices.size(), 1);
        QCOMPARE(store.pinnedViews().size(), 5);

        // A view of one's own, from its form.
        QVariantMap form = backend.view("");
        QCOMPARE(form.value("status").toString(), QString("all"));
        QCOMPARE(backend.saveView("", form), QString("A view needs a name"));
        form["name"] = QString(61, 'n');
        QCOMPARE(backend.saveView("", form), QString("A view's name can be 60 characters at most"));
        form["name"] = "  Work to do ";
        form["status"] = "active";
        form["tags"] = "#Work, ";
        form["quadrants"] = QStringList{"urgent-important", "urgent-not-important"};
        QCOMPARE(backend.saveView("", form), QString());
        QCOMPARE(store.customViews().size(), 1);
        const SmartView made = store.customViews().first();
        QCOMPARE(made.id.size(), 12);
        QCOMPARE(made.name, QString("Work to do"));
        QCOMPARE(made.criteria.tags, QStringList{"work"});
        QVERIFY(!made.builtIn);
        // Saved, it is the one that is open.
        QCOMPARE(backend.viewId(), made.id);
        QCOMPARE(backend.viewName(), QString("Work to do"));
        QCOMPARE(listed(), (QStringList{room, deck}));
        QCOMPARE(row(made.id).value("builtIn").toBool(), false);

        // Changed, it keeps its id and when it was made; an unchanged date
        // keeps the exact instant from another app, and editing the range
        // updates and validates both ends.
        SmartView ranged = made;
        ranged.criteria.dueFrom = QDateTime::fromString("2026-12-01T00:00:00.000Z", Qt::ISODateWithMs);
        QVERIFY(store.putView(ranged));
        QCOMPARE(listed(), QStringList{room});
        form = backend.view(made.id);
        QCOMPARE(form.value("tags").toString(), QString("work"));
        QCOMPARE(form.value("dueFrom").toString(), QString("2026-12-01"));
        QCOMPARE(form.value("dueUntil").toString(), QString());
        form["name"] = "Dated work";
        form["overdue"] = true;
        QCOMPARE(backend.saveView(made.id, form), QString());
        QCOMPARE(store.customViews().size(), 1);
        QCOMPARE(store.customViews().first().createdAt, made.createdAt);
        QVERIFY(store.customViews().first().updatedAt > made.updatedAt);
        QVERIFY(store.customViews().first().criteria.dueFrom.isValid());
        QCOMPARE(backend.viewName(), QString("Dated work"));
        // Invalid range or order is refused; valid bounds filter timed tasks
        // up to the end of the until day.
        form["dueFrom"] = "bad";
        QVERIFY(!backend.saveView(made.id, form).isEmpty());
        form["dueFrom"] = "2026-12-25";
        form["dueUntil"] = "2026-12-20";
        QCOMPARE(backend.saveView(made.id, form), QString("The start date must not be after the end date"));
        form["dueFrom"] = "2026-12-20";
        form["dueUntil"] = "2026-12-20";
        QVERIFY(saveWith(backend, room, {{"dueDate", "2026-12-20"}, {"dueTime", "14:30"}}).isEmpty());
        QCOMPARE(backend.saveView(made.id, form), QString());
        QCOMPARE(listed(), QStringList{room});
        form["dueFrom"] = "";
        form["dueUntil"] = "";
        QCOMPARE(backend.saveView(made.id, form), QString());
        QVERIFY(!store.customViews().first().criteria.dueFrom.isValid());
        QVERIFY(!store.customViews().first().criteria.dueUntil.isValid());
        QCOMPARE(backend.saveView("gone", form), QString("This view is no longer here"));

        // Deleted, the open view closes; a built-in one is never deleted.
        notices.clear();
        backend.deleteView("overdue");
        QVERIFY(notices.isEmpty());
        backend.deleteView(made.id);
        QCOMPARE(notices.size(), 1);
        QVERIFY(store.customViews().isEmpty());
        QCOMPARE(backend.viewId(), QString());
        QCOMPARE(backend.views().size(), 9);
    }

    void everyChangeQueuesItsSyncOperation() {
        QDateTime clock = QDateTime::fromString("2026-12-24T09:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        store.setTimeZone(QTimeZone::UTC);
        auto ops = [&](const QString &id) {
            QStringList found;
            for (const QueueItem &item : store.pendingQueue())
                if (item.taskId == id)
                    found << (item.op == QueueItem::Op::Create   ? "create"
                              : item.op == QueueItem::Op::Delete ? "delete"
                                                                 : "update");
            return found;
        };
        auto queued = [&](const QString &id) {
            QList<QueueItem> found;
            for (const QueueItem &item : store.pendingQueue())
                if (item.taskId == id)
                    found << item;
            return found;
        };
        Task draft;
        draft.title = "Write the report";
        draft.recurrence = "weekly";
        draft.dueDate = QDateTime::fromString("2026-12-25T09:00:00.000Z", Qt::ISODateWithMs);
        const Task made = *store.add(draft);

        // A new task waits to be created, with the task as it is.
        QCOMPARE(ops(made.id), QStringList{"create"});
        QCOMPARE(queued(made.id).first().payload->title, QString("Write the report"));
        QCOMPARE(queued(made.id).first().timestamp, made.updatedAt.toMSecsSinceEpoch());
        // An edit takes the place of the write that waited: the newest holds all of it.
        Task edited = made;
        edited.title = "Write the long report";
        QVERIFY(store.update(edited).has_value());
        QCOMPARE(ops(made.id), QStringList{"update"});
        QCOMPARE(queued(made.id).first().payload->title, QString("Write the long report"));
        QVERIFY(store.setQuadrant(made.id, Quadrant::DoFirst).has_value());
        QVERIFY(store.startTimer(made.id).has_value());
        QVERIFY(store.stopTimer(made.id).has_value());
        QVERIFY(store.snooze(made.id, clock.addSecs(3600)).has_value());
        QCOMPARE(ops(made.id), QStringList{"update"});
        QVERIFY(queued(made.id).first().payload->snoozedUntil.isValid());
        // Noting that a reminder was shown is this device's own business.
        const qint64 before = queued(made.id).first().id;
        QVERIFY(store.markReminderSent(made.id));
        QCOMPARE(queued(made.id).first().id, before);

        // Completing a task that repeats queues both it and the next one.
        std::optional<Task> next;
        QVERIFY(store.setCompleted(made.id, true, &next).has_value());
        QVERIFY(next.has_value());
        QCOMPARE(ops(made.id), QStringList{"update"});
        QCOMPARE(ops(next->id), QStringList{"create"});

        // Archiving deletes the server's copy: the delete carries the task
        // as archived and replaces what waited. Back out, it is created anew.
        QCOMPARE(store.archive({made.id}), QStringList{made.id});
        QCOMPARE(ops(made.id), QStringList{"delete"});
        QCOMPARE(queued(made.id).first().payload->id, made.id);
        QVERIFY(store.unarchive(made.id));
        QCOMPARE(ops(made.id), (QStringList{"delete", "create"}));
        QCOMPARE(queued(made.id).last().payload->updatedAt, clock);

        // The trash keeps what waited and adds a plain delete; a task that
        // waited for the deleted one is freed, and that is sent too.
        Task waiting;
        waiting.title = "Send the report";
        waiting.dependencies = {next->id};
        const Task dependent = *store.add(waiting);
        QVERIFY(store.remove(next->id));
        QCOMPARE(ops(next->id), (QStringList{"create", "delete"}));
        QVERIFY(!queued(next->id).last().payload.has_value());
        QCOMPARE(ops(dependent.id), QStringList{"update"});
        QVERIFY(queued(dependent.id).first().payload->dependencies.isEmpty());
        // Restored, its delete no longer waits.
        QVERIFY(store.restore(next->id));
        QCOMPARE(ops(next->id), QStringList{"create"});

        // What is deleted for good was never on the server as that.
        QVERIFY(store.remove(dependent.id));
        const qsizetype rows = store.pendingQueue().size();
        QVERIFY(store.deleteTrashed(dependent.id));
        QCOMPARE(store.pendingQueue().size(), rows);

        // A Merge sends each task it brings; a Replace deletes each task it
        // removes, with what waited for it, and sends what is new.
        const BackupImport web = BackupFile::read(read(QFINDTESTDATA("fixtures/cross-platform/web-backup-2.1.0.json")),
                                                  importTime);
        bool applied = false;
        store.importBackup(web, false, &applied);
        QVERIFY(applied);
        for (const Task &task : web.backup.tasks)
            QCOMPARE(ops(task.id), QStringList{"update"});
        const QStringList kept = ops(next->id);
        store.importBackup(web, true, &applied);
        QVERIFY(applied);
        QCOMPARE(ops(next->id), QStringList{"delete"});
        QVERIFY(!queued(next->id).first().payload.has_value());
        QCOMPARE(ops(made.id), QStringList{"delete"});
        QVERIFY(kept != ops(next->id));

        // Five failures set an item aside; asked again, it starts over.
        const QueueItem first = store.pendingQueue().first();
        for (int i = 1; i <= 5; ++i)
            store.bumpQueueRetry(first.id, "HTTP 500", 1000 * i, i == 5);
        QCOMPARE(store.failedQueue().size(), 1);
        QCOMPARE(store.failedQueue().first().retryCount, 5);
        QCOMPARE(store.failedQueue().first().lastError, QString("HTTP 500"));
        QCOMPARE(store.failedQueue().first().lastAttemptAt, 5000);
        store.requeueFailed();
        QVERIFY(store.failedQueue().isEmpty());
        QCOMPARE(store.pendingQueue().first().retryCount, 0);
        QCOMPARE(store.pendingQueue().first().lastAttemptAt, 0);
        store.markQueueItemDone(first.id);
        QVERIFY(store.pendingQueue().first().id != first.id);

        // A sign-in drops the deletes that waited, and names the plain ones.
        const QStringList dropped = store.dropQueuedDeletes();
        QVERIFY(dropped.contains(next->id) && dropped.contains(made.id));
        for (const QueueItem &item : store.pendingQueue())
            QVERIFY(item.op != QueueItem::Op::Delete);
    }

    void tasksFromBeforeTheSyncAreQueuedOnce() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        {
            // A store as the version before made it: no queue yet.
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "old-store");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec("CREATE TABLE tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL)"));
            QVERIFY(query.exec("CREATE TABLE deleted_tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL, "
                               "deleted_at INTEGER NOT NULL)"));
            QVERIFY(query.exec("CREATE TABLE settings (key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL)"));
            QVERIFY(query.exec("CREATE TABLE archived_tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL, "
                               "archived_at INTEGER NOT NULL)"));
            Task old;
            old.id = "from-before-the-sync1";
            old.title = "Made before";
            old.createdAt = old.updatedAt = importTime;
            query.prepare("INSERT INTO tasks (id, body) VALUES (?, ?)");
            query.addBindValue(old.id);
            query.addBindValue(QString::fromUtf8(QJsonDocument(old.toJson()).toJson(QJsonDocument::Compact)));
            QVERIFY(query.exec());
            QVERIFY(query.exec("PRAGMA user_version = 2"));
            query.finish();
            db.close();
        }
        QSqlDatabase::removeDatabase("old-store");
        for (int opened = 0; opened < 2; ++opened) {
            TaskStore store(path);
            QCOMPARE(store.tasks().size(), 1);
            // Its place in the queue, as it is stored, and only the once.
            QCOMPARE(store.pendingQueue().size(), 1);
            QCOMPARE(store.pendingQueue().first().taskId, QString("from-before-the-sync1"));
            QCOMPARE(store.pendingQueue().first().payload->updatedAt, importTime);
            // The device has one id, and keeps it.
            const QString device = store.deviceId();
            QVERIFY(!device.isEmpty());
            QCOMPARE(store.deviceId(), device);
        }
    }

    void theSyncWritesWithoutQueuing() {
        QDateTime clock = QDateTime::fromString("2026-12-24T09:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        int changes = 0;
        QStringList remote;
        connect(&store, &TaskStore::changed, this, [&] { ++changes; });
        connect(&store, &TaskStore::remoteChanged, this, [&](const QStringList &ids) { remote = ids; });
        Task wire;
        wire.id = "remote-task-000000001";
        wire.title = "From the phone";
        wire.createdAt = wire.updatedAt = QDateTime::fromString("2026-12-20T09:00:00.123Z", Qt::ISODateWithMs);

        // A task from the server lands as it came: no new stamp, nothing
        // queued, and nothing said until the run says so.
        QVERIFY(store.upsertFromRemote(wire));
        QCOMPARE(store.task(wire.id)->updatedAt, wire.updatedAt);
        QVERIFY(store.pendingQueue().isEmpty());
        QCOMPARE(changes, 0);
        store.announceRemote({wire.id});
        QCOMPARE(changes, 1);
        QCOMPARE(remote, QStringList{wire.id});

        // Its stamp moves only while it still holds the one that was sent.
        const qint64 stamp = wire.updatedAt.toMSecsSinceEpoch();
        QVERIFY(!store.restampIfUnchanged(wire.id, stamp - 1, stamp + 1));
        QVERIFY(store.restampIfUnchanged(wire.id, stamp, stamp + 1));
        QCOMPARE(store.task(wire.id)->updatedAt.toMSecsSinceEpoch(), stamp + 1);
        QVERIFY(store.pendingQueue().isEmpty());

        // A delete from the server leaves a task whose change still waits.
        QVERIFY(store.enqueueUpdate(*store.task(wire.id)));
        QVERIFY(!store.deleteFromRemote(wire.id));
        QVERIFY(!store.abandonToTrash(wire.id, 5000));
        QVERIFY(store.task(wire.id).has_value());
        // Given up on, the task goes to the trash, where it can be had back,
        // and its place in the queue goes.
        const QueueItem waiting = store.pendingQueue().first();
        store.bumpQueueRetry(waiting.id, "HTTP 400", 1000, true);
        QVERIFY(store.abandonToTrash(wire.id, 5000));
        QVERIFY(!store.task(wire.id).has_value());
        QCOMPARE(store.tombstoneAtMs(wire.id), std::optional<qint64>(5000));
        QCOMPARE(store.buriedTask(wire.id)->title, QString("From the phone"));
        QVERIFY(!store.isArchived(wire.id));
        QVERIFY(store.failedQueue().isEmpty());
        // A newer edit elsewhere brings it back over the tombstone.
        QVERIFY(store.removeTombstone(wire.id));
        QVERIFY(!store.tombstoneAtMs(wire.id).has_value());
        QVERIFY(store.upsertFromRemote(wire));
        QVERIFY(store.deleteFromRemote(wire.id));
        QVERIFY(store.tasks().isEmpty() && store.trashed().isEmpty());

        // What a run remembers between runs.
        QCOMPARE(store.syncCursor(), QString());
        store.setSyncCursor("2026-12-24 09:00:00.000Z");
        store.setPullContractVersion(4);
        store.setSyncOwner("user1");
        store.rememberResurrectOnSight({"a", "b"});
        store.rememberResurrectOnSight({"b", "c"});
        store.forgetResurrectOnSight({"a"});
        QCOMPARE(store.resurrectOnSight(), (QStringList{"b", "c"}));
        QCOMPARE(store.pullContractVersion(), 4);
        for (int i = 0; i < 503; ++i) {
            SyncHistoryEntry entry;
            entry.timestamp = i;
            entry.status = "success";
            entry.pulledCount = i;
            entry.triggeredBy = "auto";
            store.insertHistory(entry);
        }
        QCOMPARE(store.history(1000).size(), 500);
        QCOMPARE(store.history().size(), 50);
        QCOMPARE(store.history().first().pulledCount, 502);

        // Starting afresh takes the tasks, the queue and the cursor, and
        // leaves the owner and the device's id.
        QVERIFY(store.upsertFromRemote(wire));
        QVERIFY(store.enqueueUpdate(wire));
        QVERIFY(store.eraseTasks());
        QVERIFY(store.tasks().isEmpty() && store.pendingQueue().isEmpty());
        QCOMPARE(store.syncCursor(), QString());
        QVERIFY(store.resurrectOnSight().isEmpty());
        QCOMPARE(store.syncOwner(), QString("user1"));
    }

    void aTaskGoesToTheWireAndBack() {
        // The server's dates read leniently, and are written one way.
        const QDateTime stamp = QDateTime::fromString("2026-06-10T12:00:00.123Z", Qt::ISODateWithMs);
        QCOMPARE(PbDates::parse("2026-06-10 12:00:00.123Z"), stamp);
        QCOMPARE(PbDates::parse("2026-06-10T07:00:00.123-05:00"), stamp);
        QCOMPARE(PbDates::parse(" 2026-06-10 12:00:00Z "), stamp.addMSecs(-123));
        QCOMPARE(PbDates::parse("2026-06-10 12:00:00.123"), stamp);
        QVERIFY(!PbDates::parse("").isValid() && !PbDates::parse("soon").isValid());
        QCOMPARE(PbDates::formatWire(stamp), QString("2026-06-10T12:00:00.123Z"));
        QCOMPARE(PbDates::formatWire({}), QString());
        QCOMPARE(PbDates::cursorAfter(stamp), QString("2026-06-10 11:59:55.123Z"));

        // A stamp more than five minutes ahead is not trusted.
        QVERIFY(!RemoteStamp::isPastCeiling(stamp.addSecs(300), stamp));
        QVERIFY(RemoteStamp::isPastCeiling(stamp.addSecs(301), stamp));
        QCOMPARE(RemoteStamp::capped(stamp.addYears(70), stamp), stamp.addSecs(300));
        QVERIFY(RemoteStamp::isNewer(stamp.addSecs(1), stamp.toMSecsSinceEpoch(), stamp));
        QVERIFY(!RemoteStamp::isNewer(stamp, stamp.toMSecsSinceEpoch(), stamp));
        QVERIFY(!RemoteStamp::isNewer(stamp.addYears(70), stamp.toMSecsSinceEpoch(), stamp));
        QCOMPARE(RemoteStamp::guardedVersion("2026-06-10T12:00:00.123Z", "2026-06-10T12:00:00.123Z"),
                 QString("2026-06-10T12:00:00.124Z"));
        QCOMPARE(RemoteStamp::guardedVersion("2026-06-10T12:00:00.500Z", "2026-06-10T12:00:00.123Z"),
                 QString("2026-06-10T12:00:00.500Z"));

        Task task;
        task.id = "wire-task-00000000001";
        task.title = "Ship the parity fixes";
        task.description = "Both ends";
        task.urgent = true;
        task.completed = true;
        task.completedAt = stamp.addSecs(60);
        task.createdAt = stamp;
        task.updatedAt = stamp.addSecs(90);
        task.dueDate = stamp.addDays(1);
        task.recurrence = "weekly";
        task.tags = {"work"};
        task.subtasks = {Subtask{"s1", "One end", true}};
        task.dependencies = {"other-task-0000000001"};
        task.parentTaskId = "parent-task-000000001";
        task.notificationSent = true;
        task.lastNotificationAt = stamp.addSecs(30);
        task.snoozedUntil = stamp.addSecs(600);
        task.estimatedMinutes = 45;
        task.timeEntries = {TimeEntry{"e1", stamp, stamp.addSecs(150), QString("With notes")},
                            TimeEntry{"e2", stamp.addSecs(200), {}, std::nullopt}};
        task.savedAt = stamp.addSecs(70);
        task.focusDate = "2026-06-10";
        task.focusRank = 2;

        const QJsonObject wire = WireMapper::push(task, "this-device", "user1", 15);
        QCOMPARE(wire.value("task_id").toString(), task.id);
        QCOMPARE(wire.value("owner").toString(), QString("user1"));
        QCOMPARE(wire.value("quadrant").toString(), QString("urgent-not-important"));
        QCOMPARE(wire.value("client_updated_at").toString(), QString("2026-06-10T12:01:30.123Z"));
        QCOMPARE(wire.value("client_created_at").toString(), QString("2026-06-10T12:00:00.123Z"));
        QCOMPARE(wire.value("device_id").toString(), QString("this-device"));
        // An offset is always a number, this device's default when the task has none.
        QCOMPARE(wire.value("notify_before").toInt(-1), 15);
        QCOMPARE(wire.value("estimated_minutes").toInt(), 45);
        QCOMPARE(wire.value("time_spent").toInt(), 2);
        // Entries go as whole minutes, and one that still runs as none.
        const QJsonArray entries = wire.value("time_entries").toArray();
        QCOMPARE(entries.at(0).toObject().value("minutes").toInt(), 2);
        QCOMPARE(entries.at(0).toObject().value("startedAt").toString(), QString("2026-06-10T12:00:00.123Z"));
        QVERIFY(!entries.at(0).toObject().contains("notes"));
        QCOMPARE(entries.at(1).toObject().value("minutes").toInt(-1), 0);
        QCOMPARE(wire.value("focus_rank").toInt(), 2);
        // The record's own id and the server's dates are never written, and
        // the parent link stays on the device.
        for (const char *key : {"id", "created", "updated", "parentTaskId", "parent_task_id"})
            QVERIFY2(!wire.contains(key), key);

        // No date is sent as empty, which is what clears it on the server.
        Task bare;
        bare.id = "bare-task-00000000001";
        bare.createdAt = bare.updatedAt = stamp;
        const QJsonObject plain = WireMapper::push(bare, "this-device", "user1", 30);
        QCOMPARE(plain.value("due_date").toString("x"), QString());
        QCOMPARE(plain.value("saved_at").toString("x"), QString());
        QCOMPARE(plain.value("focus_date").toString("x"), QString());
        QCOMPARE(plain.value("focus_rank").toInt(-1), 0);
        QCOMPARE(plain.value("notify_before").toInt(), 30);
        QVERIFY(!plain.contains("estimated_minutes"));
        // With no row to read where the task is placed, that is left off.
        const QJsonObject unplaced = WireMapper::push(bare, "this-device", "user1", 30, false);
        QVERIFY(!unplaced.contains("saved_at") && !unplaced.contains("focus_date") && !unplaced.contains("focus_rank"));

        // Back with no copy here: everything from the wire, the entries
        // rebuilt from their minutes, and this device's reminder state new.
        const Task back = *WireMapper::pull(wire, nullptr);
        QCOMPARE(back.title, task.title);
        QCOMPARE(back.updatedAt, task.updatedAt);
        QCOMPARE(back.createdAt, task.createdAt);
        QCOMPARE(back.dueDate, task.dueDate);
        QCOMPARE(back.completedAt, task.completedAt);
        QCOMPARE(back.recurrence, QString("weekly"));
        QCOMPARE(back.tags, task.tags);
        QCOMPARE(back.subtasks.first().title, QString("One end"));
        QCOMPARE(back.dependencies, task.dependencies);
        QCOMPARE(back.estimatedMinutes, std::optional<int>(45));
        QCOMPARE(back.savedAt, task.savedAt);
        QCOMPARE(back.focusRank, std::optional<int>(2));
        QVERIFY(!back.parentTaskId.has_value());
        QVERIFY(!back.notificationSent && !back.snoozedUntil.isValid());
        QCOMPARE(back.timeEntries.size(), 2);
        QCOMPARE(back.timeEntries.first().endedAt, stamp.addSecs(120));
        QVERIFY(!back.timeEntries.first().notes.has_value());

        // What the server sends loosely still reads; what cannot be used does not.
        QJsonObject loose{{"task_id", "loose-task-0000000001"}, {"client_updated_at", "2026-06-10 12:00:00.123Z"},
                          {"estimated_minutes", 0}, {"focus_date", "2026-02-30"}, {"focus_rank", 1},
                          {"recurrence", "yearly"}, {"quadrant", "urgent-important"}};
        const Task lenient = *WireMapper::pull(loose, nullptr);
        QCOMPARE(lenient.createdAt, stamp);
        QVERIFY(!lenient.estimatedMinutes.has_value() && !lenient.focusDate.has_value());
        QCOMPARE(lenient.recurrence, QString("none"));
        // The quadrant is worked out from the flags, never read.
        QCOMPARE(lenient.quadrant(), Quadrant::Eliminate);
        QVERIFY(!lenient.notifyBefore.has_value());
        loose["focus_rank"] = 2.5;
        loose["focus_date"] = "2026-06-10";
        QVERIFY(!WireMapper::pull(loose, nullptr)->focusRank.has_value());
        loose["client_updated_at"] = "";
        QVERIFY(!WireMapper::pull(loose, nullptr).has_value());
        QVERIFY(!WireMapper::pull(QJsonObject{{"task_id", "abc"}, {"client_updated_at", "2026-06-10 12:00:00.123Z"}}, nullptr));
    }

    void aFirstSyncUploadsAndDownloads() {
        SyncBench b;
        Task draft;
        draft.title = "Made here";
        draft.urgent = true;
        const Task here = *b.store.add(draft);
        const Task there = b.remote("made-on-the-phone-0001", "Made on the phone");

        const SyncResult first = b.engine.run(true);
        QCOMPARE(first.error, QString());
        QCOMPARE(first.status, QString("success"));
        QVERIFY(first.clean() && !first.notSignedIn);
        QCOMPARE(first.pulled, 1);
        QCOMPARE(first.pushed, 1);
        QCOMPARE(first.conflicts, 0);
        // The phone's task is here as the phone stamped it, and nothing waits.
        QCOMPARE(b.store.tasks().size(), 2);
        QCOMPARE(b.store.task(there.id)->title, QString("Made on the phone"));
        QCOMPARE(b.store.task(there.id)->updatedAt, there.updatedAt);
        QVERIFY(b.store.pendingQueue().isEmpty());
        // This device's task is on the server, under this account and device.
        QCOMPARE(b.server.records.size(), 2);
        const QJsonObject sent = *b.server.find(here.id);
        QCOMPARE(sent.value("owner").toString(), QString("user1"));
        QCOMPARE(sent.value("device_id").toString(), b.store.deviceId());
        QCOMPARE(sent.value("quadrant").toString(), QString("urgent-not-important"));
        QCOMPARE(sent.value("client_updated_at").toString(), PbDates::formatWire(here.updatedAt));
        // A task the server did not list is created only once the server
        // has said whose session this is.
        QCOMPARE(b.server.calls, (QStringList{"list", "list", "identity", "create " + here.id, "list"}));
        // The next pull starts five seconds before the last record applied.
        QCOMPARE(b.store.syncCursor(),
                 PbDates::cursorAfter(PbDates::parse(b.server.find(there.id)->value("updated").toString())));
        QCOMPARE(b.store.pullContractVersion(), SyncEngine::pullContractVersion);
        QCOMPARE(b.store.history().size(), 1);
        QCOMPARE(b.store.history().first().triggeredBy, QString("user"));
        QCOMPARE(b.store.history().first().pushedCount, 1);
        QCOMPARE(b.store.history().first().deviceId, b.store.deviceId());

        // With nothing new on either side a run lists twice and writes nothing.
        b.server.calls.clear();
        const SyncResult second = b.engine.run(false);
        QCOMPARE(second.status, QString("success"));
        QCOMPARE(second.pulled + second.pushed + second.conflicts, 0);
        QCOMPARE(b.server.calls, (QStringList{"list", "list"}));
        QCOMPARE(b.store.history().first().triggeredBy, QString("auto"));

        // More than one page of tasks all arrive.
        for (int i = 0; i < 450; ++i)
            b.remote(QString("bulk-task-%1").arg(i, 11, 10, QChar('0')), QString("Bulk %1").arg(i));
        b.server.calls.clear();
        QCOMPARE(b.engine.run(false).pulled, 450);
        QCOMPARE(b.store.tasks().size(), 452);
        QCOMPARE(b.server.calls.count("list"), 3 + 3);
    }

    void theNewerWriteWins() {
        SyncBench b;
        const Task shared = b.remote("shared-task-000000001", "First wording");
        QCOMPARE(b.engine.run(false).pulled, 1);
        QStringList touched;
        connect(&b.store, &TaskStore::remoteChanged, this, [&](const QStringList &ids) { touched = ids; });

        // Edited here, then on the phone: the phone's is the newer and
        // wins, and the edit that waited here is dropped.
        b.wait(10);
        Task mine = *b.store.task(shared.id);
        mine.title = "Edited here";
        QVERIFY(b.store.update(mine).has_value());
        Task theirs = shared;
        theirs.title = "Edited on the phone";
        theirs.updatedAt = b.clock.addSecs(20);
        b.server.put(theirs);
        b.wait(60);
        SyncResult result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.conflicts, 1);
        QCOMPARE(result.pulled, 1);
        QCOMPARE(result.pushed, 0);
        QCOMPARE(b.store.task(shared.id)->title, QString("Edited on the phone"));
        QCOMPARE(b.store.task(shared.id)->updatedAt, theirs.updatedAt);
        QVERIFY(b.store.pendingQueue().isEmpty());
        QCOMPARE(b.server.find(shared.id)->value("title").toString(), QString("Edited on the phone"));
        // The run says which tasks it changed, once.
        QCOMPARE(touched, QStringList{shared.id});

        // Edited here again: now this is the newer, and the server takes
        // it through the guarded route, against the version it listed.
        b.wait(60);
        mine = *b.store.task(shared.id);
        mine.title = "Edited here last";
        QVERIFY(b.store.update(mine).has_value());
        b.server.calls.clear();
        result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pushed, 1);
        QCOMPARE(result.conflicts, 0);
        QCOMPARE(b.server.find(shared.id)->value("title").toString(), QString("Edited here last"));
        QCOMPARE(b.server.find(shared.id)->value("id").toString(), QString("rec1"));
        QCOMPARE(b.server.calls, (QStringList{"list", "list", "update " + shared.id, "list"}));

        // The same stamp on both sides and a write that waits: it is sent
        // one millisecond on, and the row here takes that stamp too.
        const Task same = *b.store.task(shared.id);
        QVERIFY(b.store.enqueueUpdate(same));
        result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pushed, 1);
        QCOMPARE(b.store.task(shared.id)->updatedAt, same.updatedAt.addMSecs(1));
        QCOMPARE(b.server.find(shared.id)->value("client_updated_at").toString(),
                 PbDates::formatWire(same.updatedAt.addMSecs(1)));
        QCOMPARE(b.engine.run(false).pulled, 0);

        // A stamp from the far future is taken in at five minutes ahead.
        Task skewed = b.remote("skewed-task-000000001", "From a broken clock");
        skewed.updatedAt = QDateTime::fromString("2099-01-01T00:00:00.000Z", Qt::ISODateWithMs);
        b.server.put(skewed);
        QCOMPARE(b.engine.run(false).pulled, 1);
        QCOMPARE(b.store.task(skewed.id)->updatedAt, b.clock.addSecs(300));
        // An edit here then heals the record: the far stamp does not
        // overrule a write that waits, and is never the newer one.
        b.wait(10);
        Task healed = *b.store.task(skewed.id);
        healed.title = "Set right here";
        const Task written = *b.store.update(healed);
        result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pushed, 1);
        QCOMPARE(b.store.task(skewed.id)->title, QString("Set right here"));
        QCOMPARE(b.server.find(skewed.id)->value("title").toString(), QString("Set right here"));
        QCOMPARE(b.server.find(skewed.id)->value("client_updated_at").toString(), PbDates::formatWire(written.updatedAt));
    }

    void whatIsThisDevicesOwnSurvivesAPull() {
        SyncBench b;
        Task draft;
        draft.title = "Call the bank";
        draft.dueDate = b.clock.addDays(1);
        const Task made = *b.store.add(draft);
        // This device has shown its reminder, tracked ten minutes with a
        // note, and knows which task this one followed.
        QVERIFY(b.store.markReminderSent(made.id));
        QVERIFY(b.store.startTimer(made.id).has_value());
        b.wait(600);
        QVERIFY(b.store.stopTimer(made.id).has_value());
        Task own = *b.store.task(made.id);
        own.parentTaskId = "parent-task-000000001";
        own.timeEntries[0].notes = "At the branch";
        own.snoozedUntil = b.clock.addSecs(3600);
        QVERIFY(b.store.update(own).has_value());
        QCOMPARE(b.engine.run(false).pushed, 1);

        // The phone rewords it. Its record says nothing of all that.
        Task theirs = *b.store.task(made.id);
        theirs.title = "Call the bank today";
        theirs.updatedAt = b.clock.addSecs(30);
        b.server.put(theirs);
        QJsonObject *record = b.server.find(made.id);
        (*record)["notification_sent"] = false;
        (*record)["snoozed_until"] = "";
        (*record)["time_entries"] = QJsonArray{QJsonObject{{"id", "e"}, {"startedAt", "2026-12-24T12:00:00.000Z"}, {"minutes", 10}}};
        b.wait(60);
        QCOMPARE(b.engine.run(false).pulled, 1);
        Task after = *b.store.task(made.id);
        QCOMPARE(after.title, QString("Call the bank today"));
        QVERIFY(after.notificationSent);
        QVERIFY(after.lastNotificationAt.isValid());
        QVERIFY(after.snoozedUntil.isValid());
        QCOMPARE(after.parentTaskId, std::optional<QString>("parent-task-000000001"));
        QCOMPARE(after.timeEntries.size(), 1);
        QCOMPARE(after.timeEntries.first().notes, std::optional<QString>("At the branch"));

        // The phone then moves the due date: a new date is a new reminder,
        // so this device's reminder state starts over. The entries stay.
        theirs.dueDate = b.clock.addDays(3);
        theirs.updatedAt = b.clock.addSecs(30);
        b.server.put(theirs);
        b.wait(60);
        QCOMPARE(b.engine.run(false).pulled, 1);
        after = *b.store.task(made.id);
        QCOMPARE(after.dueDate, theirs.dueDate);
        QVERIFY(!after.notificationSent && !after.lastNotificationAt.isValid() && !after.snoozedUntil.isValid());
        QCOMPARE(after.timeEntries.first().notes, std::optional<QString>("At the branch"));
    }

    void whatIsPutAwayStaysAwayUnlessEditedSince() {
        SyncBench b;
        const Task win = b.add("Old win");
        QVERIFY(b.store.setCompleted(win.id, true).has_value());
        const Task rent = b.add("Pay the rent");
        const Task plan = b.add("Plan the trip");
        QCOMPARE(b.engine.run(false).pushed, 3);

        // Archived here: the server's copy, no newer than the archiving,
        // does not bring it back, and the archive's delete removes it there.
        b.wait(100);
        QCOMPARE(b.store.archive({win.id}), QStringList{win.id});
        SyncResult result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pushed, 1);
        QVERIFY(!b.server.find(win.id));
        QCOMPARE(b.store.archived().size(), 1);
        QVERIFY(!b.store.task(win.id).has_value());

        // Deleted here, then edited on the phone: the edit is the later
        // word. The task comes back out of the trash, and the delete that
        // waited is dropped.
        b.wait(100);
        QVERIFY(b.store.remove(rent.id));
        Task theirs = rent;
        theirs.title = "Pay the rent early";
        theirs.updatedAt = b.clock.addSecs(50);
        b.server.put(theirs);
        b.wait(100);
        result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(b.store.task(rent.id)->title, QString("Pay the rent early"));
        QVERIFY(b.store.trashed().isEmpty());
        QVERIFY(b.store.pendingQueue().isEmpty());
        QVERIFY(b.server.find(rent.id));

        // Archived here from a copy the phone had since edited: the phone's
        // edit is not deleted with it.
        b.wait(100);
        QVERIFY(b.store.setCompleted(plan.id, true).has_value());
        QCOMPARE(b.engine.run(false).pushed, 1);
        Task replanned = *b.store.task(plan.id);
        replanned.title = "Plan the longer trip";
        replanned.completed = false;
        replanned.updatedAt = b.clock.addSecs(40);
        b.server.put(replanned);
        b.wait(10);
        QCOMPARE(b.store.archive({plan.id}), QStringList{plan.id});
        b.wait(100);
        result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QVERIFY(b.server.find(plan.id));
        // The phone's edit is newer than the archiving, so it is back here too.
        QCOMPARE(b.store.task(plan.id)->title, QString("Plan the longer trip"));
        QCOMPARE(b.store.archived().size(), 1);
    }

    void deletesReachTheServerAndComeFromIt() {
        SyncBench b;
        const Task stays = b.add("Stays");
        const Task goesHere = b.add("Deleted here");
        const Task goesThere = b.add("Deleted on the phone");
        QCOMPARE(b.engine.run(false).pushed, 3);

        QVERIFY(b.store.remove(goesHere.id));
        b.server.records.removeIf([&](const QJsonObject &record) { return record.value("task_id") == goesThere.id; });
        b.server.calls.clear();
        SyncResult result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pushed, 1);
        QCOMPARE(b.server.records.size(), 1);
        // The one deleted here is in the trash; the one deleted on the
        // phone is simply gone, once the server has confirmed the account.
        QCOMPARE(b.store.tasks().size(), 1);
        QCOMPARE(b.store.tasks().first().id, stays.id);
        QCOMPARE(b.store.trashed().size(), 1);
        QCOMPARE(b.store.trashed().first().task.id, goesHere.id);
        QVERIFY(b.server.calls.contains("identity"));

        // A task whose upload has not got through is kept: the server not
        // having it means nothing yet.
        const Task waiting = b.add("Not sent yet");
        b.server.failTaskIds << waiting.id;
        result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QVERIFY(b.store.task(waiting.id).has_value());
        QCOMPARE(b.store.pendingQueue().size(), 1);
        QCOMPARE(b.store.pendingQueue().first().retryCount, 1);
        QVERIFY(b.store.pendingQueue().first().lastError.contains("HTTP 500"));
        // It is not tried again before its wait is over.
        b.server.calls.clear();
        b.engine.run(false);
        QVERIFY(!b.server.calls.contains("create " + waiting.id));
        // Five failures set it aside, and the run is partly done. Its
        // content never reached the server, so the task goes to the trash,
        // where it can be had back, and not away.
        for (const int seconds : {6, 11, 31, 61}) {
            b.wait(seconds);
            result = b.engine.run(false);
        }
        QCOMPARE(result.status, QString("partial"));
        QVERIFY(result.clean());
        QVERIFY(!b.store.task(waiting.id).has_value());
        QCOMPARE(b.store.trashed().size(), 2);
        QVERIFY(b.store.pendingQueue().isEmpty() && b.store.failedQueue().isEmpty());

        // A token the server refuses lists as an empty account. Nothing is
        // deleted on the strength of that: the run stops and says the
        // session is over.
        b.server.guest = true;
        result = b.engine.run(false);
        QCOMPARE(result.status, QString("error"));
        QVERIFY(result.notSignedIn);
        QCOMPARE(b.store.tasks().size(), 1);
        // The same for an account that is not this one, though that session stands.
        b.server.guest = false;
        b.server.owner = "someone-else";
        b.server.records.clear();
        result = b.engine.run(false);
        QCOMPARE(result.status, QString("error"));
        QVERIFY(!result.notSignedIn);
        QCOMPARE(b.store.tasks().size(), 1);
    }

    void aPushThatIsRefusedLosesNothing() {
        SyncBench b;
        const Task one = b.add("One");
        const Task two = b.add("Two");

        // Told to slow down, the push stops: nothing is charged a try.
        b.server.rateLimited = true;
        SyncResult result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pushed, 0);
        QCOMPARE(b.store.pendingQueue().size(), 2);
        QCOMPARE(b.store.pendingQueue().first().retryCount, 0);
        QCOMPARE(b.server.calls.count("create " + two.id), 0);
        b.server.rateLimited = false;
        QCOMPARE(b.engine.run(false).pushed, 2);

        // Another device wrote since the listing: the change stays queued,
        // uncharged, for the next run to decide.
        b.wait(10);
        Task edited = *b.store.task(one.id);
        edited.title = "One, edited";
        QVERIFY(b.store.update(edited).has_value());
        b.server.conflictTaskIds << one.id;
        result = b.engine.run(false);
        QCOMPARE(result.status, QString("success"));
        QCOMPARE(b.store.pendingQueue().size(), 1);
        QCOMPARE(b.store.pendingQueue().first().retryCount, 0);
        b.server.conflictTaskIds.clear();

        // A record whose version cannot be read is never written over.
        (*b.server.find(one.id))["client_updated_at"] = "";
        b.server.calls.clear();
        result = b.engine.run(false);
        QVERIFY(!b.server.calls.contains("update " + one.id));
        QCOMPARE(b.store.pendingQueue().first().retryCount, 1);
        QCOMPARE(b.store.pendingQueue().first().lastError, QString("Remote task version is missing or malformed"));
        QCOMPARE(b.store.task(one.id)->title, QString("One, edited"));

        // A task that was made and deleted before it was ever sent is not
        // created on the server only to be deleted.
        const Task brief = b.add("Brief");
        QVERIFY(b.store.remove(brief.id));
        b.server.calls.clear();
        b.engine.run(false);
        QVERIFY(!b.server.calls.contains("create " + brief.id) && !b.server.calls.contains("delete " + brief.id));
        for (const QueueItem &item : b.store.pendingQueue())
            QVERIFY(item.taskId != brief.id);
    }

    void aRunNeedsItsAccountThroughout() {
        SyncBench b;
        const Task waiting = b.add("Waits for a sign-in");

        // Signed out, a run does nothing at all, and says why.
        b.owner.clear();
        SyncResult result = b.engine.run(false);
        QCOMPARE(result.status, QString("error"));
        QVERIFY(result.notSignedIn);
        QVERIFY(b.server.calls.isEmpty());
        QCOMPARE(b.store.pendingQueue().size(), 1);
        QCOMPARE(b.store.history().first().status, QString("error"));

        // Signed out while a run is under way: it stops before its next
        // write, and no change is charged a try.
        b.owner = "user1";
        int lists = 0;
        b.server.onList = [&] {
            if (++lists == 2)
                b.owner.clear();
        };
        result = b.engine.run(false);
        QCOMPARE(result.status, QString("error"));
        QVERIFY(result.error.contains("session ended"));
        QVERIFY(b.server.records.isEmpty());
        QCOMPARE(b.store.pendingQueue().first().retryCount, 0);
        QCOMPARE(b.store.pullContractVersion(), 0);
        b.server.onList = {};
        b.owner = "user1";
        QCOMPARE(b.engine.run(false).pushed, 1);

        // A listing that cannot be trusted end to end stops the run, and
        // nothing is deleted on the strength of part of one.
        const Task other = b.add("Another");
        QCOMPARE(b.engine.run(false).pushed, 1);
        QJsonObject twin = *b.server.find(other.id);
        twin["id"] = "rec-twin";
        b.server.records << twin;
        result = b.engine.run(false);
        QCOMPARE(result.status, QString("error"));
        QVERIFY(result.error.contains("duplicate"));
        b.server.records.removeLast();
        // A record that does not read is counted and not listed.
        b.server.records << QJsonObject{{"id", "rec-odd"}, {"updated", b.server.tick()}};
        b.server.records.removeIf([&](const QJsonObject &record) { return record.value("task_id") == waiting.id; });
        result = b.engine.run(false);
        QCOMPARE(result.status, QString("error"));
        QVERIFY(result.error.contains("listed"));
        QVERIFY(b.store.task(waiting.id).has_value());
    }

    void deletesDroppedAtASignInComeBack() {
        SyncBench b;
        const Task kept = b.add("Deleted while signed out");
        QCOMPARE(b.engine.run(false).pushed, 1);

        // Deleted while signed out; then a sign-in drops the delete that
        // waited and remembers the task.
        b.wait(10);
        QVERIFY(b.store.remove(kept.id));
        b.store.rememberResurrectOnSight(b.store.dropQueuedDeletes());
        QCOMPARE(b.store.resurrectOnSight(), QStringList{kept.id});
        const SyncResult result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        QCOMPARE(result.pulled, 1);
        // The server's copy is back in the matrix, and it is forgotten.
        QVERIFY(b.store.task(kept.id).has_value());
        QVERIFY(b.store.trashed().isEmpty());
        QVERIFY(b.store.resurrectOnSight().isEmpty());
        QVERIFY(b.server.find(kept.id));
    }

    void aFieldAnOlderBuildNeverReadIsFetchedOnce() {
        SyncBench b;
        const Task picked = b.add("Picked on the phone");
        const Task newer = b.add("Newer here");
        QCOMPARE(b.engine.run(false).pushed, 2);
        QCOMPARE(b.store.pullContractVersion(), 4);

        // As if an older build had synced this store: the server has a
        // pick for each task that this device never read. One task is
        // otherwise the same on both sides; the other was edited here since.
        b.store.setPullContractVersion(3);
        for (const Task &task : {picked, newer}) {
            (*b.server.find(task.id))["focus_date"] = "2026-12-24";
            (*b.server.find(task.id))["focus_rank"] = 1;
        }
        b.wait(10);
        Task edited = *b.store.task(newer.id);
        edited.title = "Newer here, edited";
        const Task written = *b.store.update(edited);
        const QString cursor = b.store.syncCursor();

        const SyncResult result = b.engine.run(false);
        QCOMPARE(result.error, QString());
        // The same version is taken whole, and is no conflict.
        QCOMPARE(result.conflicts, 0);
        QCOMPARE(b.store.task(picked.id)->focusRank, std::optional<int>(1));
        // The task that is newer here keeps its words and its stamp and
        // gains only the pick, which its push then does not clear.
        QCOMPARE(b.store.task(newer.id)->title, QString("Newer here, edited"));
        QCOMPARE(b.store.task(newer.id)->updatedAt, written.updatedAt);
        QCOMPARE(b.store.task(newer.id)->focusDate, std::optional<QString>("2026-12-24"));
        QCOMPARE(b.server.find(newer.id)->value("title").toString(), QString("Newer here, edited"));
        QCOMPARE(b.server.find(newer.id)->value("focus_rank").toInt(), 1);
        QCOMPARE(b.store.pullContractVersion(), 4);
        // The cursor did not move back for it.
        QVERIFY(b.store.syncCursor() >= cursor);
    }

    void theServerIsAskedAsItExpects() {
        QMutex mutex;
        StubResponse next;
        StubServer stub([&](const StubRequest &) {
            QMutexLocker lock(&mutex);
            return next;
        });
        auto answer = [&](int status, const QByteArray &body) {
            QMutexLocker lock(&mutex);
            next = {status, body};
        };
        QString token = "the-raw-token";
        PocketBaseApi api(stub.url(), [&] { return token; });

        // A listing: the page, 200 to a page, oldest write first, from the cursor on.
        answer(200, "{\"page\":2,\"perPage\":200,\"totalPages\":3,\"totalItems\":401,\"items\":["
                    "{\"id\":\"rec1\",\"task_id\":\"task-000000000000001\",\"title\":\"One\",\"updated\":\"2026-12-24 11:00:01.000Z\"},"
                    "{\"id\":\"rec2\",\"title\":\"No task id\"}]}");
        const TaskListPage page = api.listTasks(2, "2026-12-01 00:00:00.000Z");
        QCOMPARE(page.page, 2);
        QCOMPARE(page.totalPages, 3);
        QCOMPARE(page.totalItems, 401);
        // A record that does not read is left out, and still counted above.
        QCOMPARE(page.items.size(), 1);
        QCOMPARE(page.items.first().value("updated").toString(), QString("2026-12-24 11:00:01.000Z"));
        StubRequest sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("GET"));
        QCOMPARE(sent.path, QString("/api/collections/tasks/records"));
        QCOMPARE(sent.query.queryItemValue("page"), QString("2"));
        QCOMPARE(sent.query.queryItemValue("perPage"), QString("200"));
        QCOMPARE(sent.query.queryItemValue("sort"), QString("updated,id"));
        QCOMPARE(sent.query.queryItemValue("filter", QUrl::FullyDecoded), QString("updated >= \"2026-12-01 00:00:00.000Z\""));
        // The token goes as it is.
        QCOMPARE(sent.authorization, QByteArray("the-raw-token"));

        // A new record goes without an id of its own; the server gives one.
        answer(200, "{\"id\":\"rec9\",\"task_id\":\"task-000000000000002\",\"client_updated_at\":\"2026-12-24T12:00:00.000Z\"}");
        const QJsonObject wire{{"id", "never-sent"}, {"task_id", "task-000000000000002"}, {"title", "Two"},
                               {"client_updated_at", "2026-12-24T12:00:00.000Z"}, {"created", "x"}, {"updated", "y"}};
        QCOMPARE(api.createTask(wire).value("id").toString(), QString("rec9"));
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("POST"));
        QCOMPARE(sent.path, QString("/api/collections/tasks/records"));
        QCOMPARE(sent.contentType, QByteArray("application/json"));
        QVERIFY(!sent.json().contains("id"));
        QCOMPARE(sent.json().value("title").toString(), QString("Two"));
        // An answer that is no record is no success.
        answer(200, "not json");
        QVERIFY_THROWS_EXCEPTION(HttpError, api.createTask(wire));

        // A change goes through the guarded route, with the version it
        // expects to find and only the keys the server lets be written.
        answer(200, "{}");
        api.updateTaskGuarded("rec 9", "2026-12-24T11:00:00.000Z", wire);
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("PATCH"));
        QCOMPARE(sent.path, QString("/api/gsd/tasks/rec 9"));
        QCOMPARE(sent.json().value("expected_version").toString(), QString("2026-12-24T11:00:00.000Z"));
        const QJsonObject data = sent.json().value("data").toObject();
        QCOMPARE(data.value("task_id").toString(), QString("task-000000000000002"));
        QVERIFY(!data.contains("id") && !data.contains("created") && !data.contains("updated"));
        // And so does a delete, which says what it expects in a body.
        api.deleteTaskGuarded("rec9", "2026-12-24T11:00:00.000Z");
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("DELETE"));
        QCOMPARE(sent.path, QString("/api/gsd/tasks/rec9"));
        QCOMPARE(sent.json().value("expected_version").toString(), QString("2026-12-24T11:00:00.000Z"));

        // Each refusal is told apart, since each means something else.
        answer(429, "{}");
        QVERIFY_THROWS_EXCEPTION(RateLimited, api.listTasks(1, PbDates::epochCursor));
        answer(412, "{}");
        QVERIFY_THROWS_EXCEPTION(VersionConflict, api.deleteTaskGuarded("rec9", "v"));
        for (const int status : {401, 403}) {
            answer(status, "{}");
            try {
                api.listTasks(1, PbDates::epochCursor);
                QFAIL("A refused request went through.");
            } catch (const Unauthorized &refused) {
                // Only the server refusing the token ends the session.
                QCOMPARE(refused.endsSession(), status == 401);
            }
        }
        answer(500, "{\"message\":\"Something went wrong.\"}");
        try {
            api.listTasks(1, PbDates::epochCursor);
            QFAIL("A failed request went through.");
        } catch (const HttpError &failure) {
            QCOMPARE(failure.code, 500);
            QVERIFY(QString::fromStdString(failure.what()).contains("Something went wrong."));
        }

        // Who the server takes this session for.
        answer(200, "{\"token\":\"fresh\",\"record\":{\"id\":\"user1\",\"email\":\"someone@example.com\"}}");
        api.confirmIdentity("user1");
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("POST"));
        QCOMPARE(sent.path, QString("/api/collections/users/auth-refresh"));
        QCOMPARE(sent.authorization, QByteArray("the-raw-token"));
        QVERIFY_THROWS_EXCEPTION(IdentityMismatch, api.confirmIdentity("someone-else"));

        // What is asked before there is a sign-in carries no token, and
        // with none held, none is sent.
        answer(200, "{\"oauth2\":{\"providers\":[{\"name\":\"github\",\"displayName\":\"GitHub\",\"state\":\"s\","
                    "\"authURL\":\"https://example.com/auth?redirect_uri=\",\"codeVerifier\":\"v\"},{\"displayName\":\"Nameless\"}]}}");
        const QList<OAuthProvider> providers = api.authMethods();
        QCOMPARE(providers.size(), 1);
        QCOMPARE(providers.first().name, QString("github"));
        QCOMPARE(providers.first().codeVerifier, QString("v"));
        QVERIFY(stub.requests().last().authorization.isEmpty());
        token.clear();
        answer(200, "{\"items\":[]}");
        api.listTasks(1, PbDates::epochCursor);
        QVERIFY(stub.requests().last().authorization.isEmpty());

        // With no server there, the network is what failed.
        PocketBaseApi nowhere("http://127.0.0.1:1", [] { return QString(); });
        QVERIFY_THROWS_EXCEPTION(NetworkError, nowhere.listTasks(1, PbDates::epochCursor));

        // Account erasure routes: transactional endpoint, direct task
        // delete, and user record delete.
        token = "the-raw-token";
        answer(204, "");
        api.deleteAccountViaRoute();
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("DELETE"));
        QCOMPARE(sent.path, QString("/api/gsd/account"));
        QCOMPARE(sent.authorization, QByteArray("the-raw-token"));
        api.deleteTaskDirect("rec 9");
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("DELETE"));
        QCOMPARE(sent.path, QString("/api/collections/tasks/records/rec 9"));
        api.deleteUserRecord("user 1");
        sent = stub.requests().last();
        QCOMPARE(sent.verb, QByteArray("DELETE"));
        QCOMPARE(sent.path, QString("/api/collections/users/records/user 1"));
    }

    void syncHistoryTracksRunsTotalsAndClears() {
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(1); });
        QCOMPARE(store.historyStats().totalSyncs, 0);

        for (int i = 0; i < 55; ++i) {
            SyncHistoryEntry entry;
            entry.timestamp = clock.addSecs(i).toMSecsSinceEpoch();
            entry.status = (i % 5 == 0) ? "error" : (i % 5 == 1) ? "partial" : "success";
            entry.pushedCount = 2;
            entry.pulledCount = 1;
            entry.triggeredBy = (i % 2 == 0) ? "user" : "auto";
            store.insertHistory(entry);
        }
        // Recent list caps at 50 while stats sum across all retained runs.
        QCOMPARE(store.history(50).size(), 50);
        const SyncHistoryStats stats = store.historyStats();
        QCOMPARE(stats.totalSyncs, 55);
        QCOMPARE(stats.successful, 33);
        QCOMPARE(stats.pushed, 110);
        QCOMPARE(stats.pulled, 55);

        SyncCoordinator coordinator(&store, SyncCoordinator::Options());
        QCOMPARE(coordinator.history().size(), 50);
        QCOMPARE(coordinator.historyCount(), 55);
        QCOMPARE(coordinator.historyStats().value("successful").toInt(), 33);
        int historySignals = 0;
        connect(&coordinator, &SyncCoordinator::historyChanged, this, [&] { ++historySignals; });
        coordinator.clearHistory();
        QCOMPARE(historySignals, 1);
        QVERIFY(coordinator.history().isEmpty());
        QCOMPARE(coordinator.historyCount(), 0);
        QCOMPARE(store.historyStats().totalSyncs, 0);
    }

    void accountDeletionFollowsTheContract() {
        // 1. Transactional route succeeds directly without falling back.
        {
            FakeServer server;
            server.accountRouteDeployed = true;
            Task t;
            t.id = "task-000000000000001";
            t.title = "On server";
            t.createdAt = t.updatedAt = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
            server.put(t);
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::Deleted);
            QVERIFY(server.accountDeletedOnServer);
            QVERIFY(server.records.isEmpty());
            QCOMPARE(server.calls, QStringList{"deleteAccountRoute"});
        }
        // 2. Auth or non-404 errors on the route stop immediately without fallback.
        {
            FakeServer server;
            server.guest = true;
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::SessionExpired);
            QCOMPARE(server.calls, QStringList{"deleteAccountRoute"});
        }
        {
            FakeServer server;
            server.accountRouteDeployed = true;
            server.routeFailureStatus = 500;
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::Failed);
            QCOMPARE(server.calls, QStringList{"deleteAccountRoute"});
        }
        // 3. 404 falls back to listing, deleting each task, confirming identity
        //    on the empty pass, and deleting the user record.
        {
            FakeServer server;
            for (int i = 0; i < 3; ++i) {
                Task t;
                t.id = QString("task-00000000000000%1").arg(i);
                t.title = QString("Task %1").arg(i);
                t.createdAt = t.updatedAt = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
                server.put(t);
            }
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::Deleted);
            QVERIFY(server.accountDeletedOnServer);
            QVERIFY(server.records.isEmpty());
            QVERIFY(server.calls.contains("identity"));
            QVERIFY(server.calls.contains("deleteUser user1"));
        }
        // 4. Empty listing with a wrong owner/guest token never touches deleteUser.
        {
            FakeServer server;
            server.owner = "someone-else";
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::SessionExpired);
            QVERIFY(!server.calls.contains("deleteUser user1"));
        }
        // 5. Failing after deleting at least one task surfaces PartialRetry,
        //    or PartialAuthRejected on auth rejection, and leaves user record intact.
        {
            FakeServer server;
            for (int i = 0; i < 2; ++i) {
                Task t;
                t.id = QString("task-00000000000001%1").arg(i);
                t.title = QString("Task %1").arg(i);
                t.createdAt = t.updatedAt = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
                server.put(t);
            }
            server.failDeleteTaskDirectAfter = 1;
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::PartialRetry);
            QVERIFY(!server.accountDeletedOnServer);
            QCOMPARE(server.records.size(), 1);
        }
        {
            FakeServer server;
            Task t;
            t.id = "task-000000000000020";
            t.title = "Task";
            t.createdAt = t.updatedAt = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
            server.put(t);
            server.failDeleteUserRecord = true;
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::PartialRetry);
            QVERIFY(!server.accountDeletedOnServer);
        }
        // 6. Tasks reappearing past maxPasses (3) never delete the user record.
        {
            struct ReappearingServer : FakeServer {
                TaskListPage listTasks(int page, const QString &cursor) override {
                    if (records.isEmpty()) {
                        Task t;
                        t.id = "task-reappearing-001";
                        t.title = "Reappearing";
                        t.createdAt = t.updatedAt = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
                        put(t);
                    }
                    return FakeServer::listTasks(page, cursor);
                }
            } server;
            QCOMPARE(AccountDeleter::run(server, "user1", 0), DeleteAccountOutcome::PartialRetry);
            QVERIFY(!server.accountDeletedOnServer);
            QVERIFY(!server.calls.contains("deleteUser user1"));
        }
    }

    void accountDeletionCoordinatesLocalStateAndErrors() {
        auto signIn = [](SyncDesk &desk) {
            desk.sync->signIn("google");
            QTRY_COMPARE(desk.opened.size(), 1);
            desk.opened.clear();
            desk.sync->openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
            QTRY_VERIFY(desk.sync->signedIn());
            QTRY_VERIFY(!desk.sync->busy());
        };

        // Keeping local tasks deletes remote account + tasks, clears sync state
        // and token, and keeps local tasks/views intact.
        {
            PocketBaseStub pocketbase;
            StubServer stub(pocketbase.handler());
            SyncDesk desk(stub.url());
            Task draft;
            draft.title = "Keep me locally";
            const Task kept = *desk.store.add(draft);
            SmartView custom;
            custom.id = "custom-view-1";
            custom.name = "My view";
            custom.createdAt = custom.updatedAt = desk.clock;
            QVERIFY(desk.store.putView(custom));
            desk.sync->start();
            signIn(desk);
            QCOMPARE(desk.sync->historyCount(), 1);

            int deletedSignals = 0;
            bool erasedSignal = true;
            connect(desk.sync.get(), &SyncCoordinator::accountDeleted, this, [&](bool erased) {
                ++deletedSignals;
                erasedSignal = erased;
            });
            desk.sync->deleteAccount(false);
            QTRY_COMPARE(deletedSignals, 1);
            QVERIFY(!erasedSignal);
            QVERIFY(!desk.sync->signedIn());
            QVERIFY(desk.tokens.load().isEmpty());
            QCOMPARE(desk.sync->deletionProblem(), QString());
            QVERIFY(desk.store.task(kept.id).has_value());
            QCOMPARE(desk.store.customViews().size(), 1);
            QVERIFY(desk.store.syncCursor().isEmpty());
            QVERIFY(desk.store.pendingQueue().isEmpty());
            QMutexLocker lock(&pocketbase.mutex);
            QVERIFY(pocketbase.server.accountDeletedOnServer);
            QVERIFY(pocketbase.server.records.isEmpty());
        }

        // Erasing local data wipes tasks, archive, trash, custom views and
        // sync history once remote deletion succeeds.
        {
            PocketBaseStub pocketbase;
            StubServer stub(pocketbase.handler());
            SyncDesk desk(stub.url());
            Task draft;
            draft.title = "Erase me everywhere";
            const Task gone = *desk.store.add(draft);
            Task archived;
            archived.title = "Archived";
            archived.completed = true;
            archived.completedAt = desk.clock;
            const Task done = *desk.store.add(archived);
            QCOMPARE(desk.store.archive({done.id}), QStringList{done.id});
            SmartView custom;
            custom.id = "custom-view-2";
            custom.name = "Gone view";
            custom.createdAt = custom.updatedAt = desk.clock;
            QVERIFY(desk.store.putView(custom));
            desk.sync->start();
            signIn(desk);
            QVERIFY(desk.store.task(gone.id).has_value());

            int deletedSignals = 0;
            bool erasedSignal = false;
            connect(desk.sync.get(), &SyncCoordinator::accountDeleted, this, [&](bool erased) {
                ++deletedSignals;
                erasedSignal = erased;
            });
            desk.sync->deleteAccount(true);
            QTRY_COMPARE(deletedSignals, 1);
            QVERIFY(erasedSignal);
            QVERIFY(!desk.sync->signedIn());
            QVERIFY(desk.tokens.load().isEmpty());
            QVERIFY(desk.store.tasks().isEmpty());
            QVERIFY(desk.store.archived().isEmpty());
            QVERIFY(desk.store.trashed().isEmpty());
            QVERIFY(desk.store.customViews().isEmpty());
            QCOMPARE(desk.sync->historyCount(), 0);
            QVERIFY(desk.store.syncOwner().isEmpty());
        }

        // Partial remote failure must sign out locally so the next sync does
        // not wipe local tasks, while keeping every local task intact.
        {
            PocketBaseStub pocketbase;
            StubServer stub(pocketbase.handler());
            SyncDesk desk(stub.url());
            Task d1, d2;
            d1.title = "One";
            d2.title = "Two";
            desk.store.add(d1);
            desk.store.add(d2);
            desk.sync->start();
            signIn(desk);
            {
                QMutexLocker lock(&pocketbase.mutex);
                pocketbase.server.failDeleteTaskDirectAfter = 1;
            }
            desk.sync->deleteAccount(true);
            QTRY_VERIFY(!desk.sync->deletingAccount());
            QVERIFY(!desk.sync->signedIn());
            QVERIFY(desk.tokens.load().isEmpty());
            QCOMPARE(desk.sync->deletionProblem(), QString("partial-retry"));
            QCOMPARE(desk.store.tasks().size(), 2);
        }

        // A failure before anything is erased keeps the session and local data.
        {
            PocketBaseStub pocketbase;
            StubServer stub(pocketbase.handler());
            SyncDesk desk(stub.url());
            Task d;
            d.title = "Safe";
            desk.store.add(d);
            desk.sync->start();
            signIn(desk);
            {
                QMutexLocker lock(&pocketbase.mutex);
                pocketbase.server.accountRouteDeployed = true;
                pocketbase.server.routeFailureStatus = 500;
            }
            desk.sync->deleteAccount(true);
            QTRY_VERIFY(!desk.sync->deletingAccount());
            QVERIFY(desk.sync->signedIn());
            QCOMPARE(desk.sync->deletionProblem(), QString("failed"));
            QCOMPARE(desk.store.tasks().size(), 1);
        }
    }

    void aSignInIsMadeKeptAndRefreshed() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        QDateTime clock = pocketbase.now;
        SyncSession session;
        MemoryTokenStore tokens;
        PocketBaseApi api(stub.url(), [&] { return session.token(); });
        SyncAuth auth(api, tokens, session, [&] { return clock; });

        // A token says whose it is and when it ends, or it is no token.
        const QString sample = makeJwt("user1", clock.addDays(14));
        QCOMPARE(Jwt::decode(sample)->userId, QString("user1"));
        QCOMPARE(Jwt::decode(sample)->expiresAt, clock.addDays(14));
        QVERIFY(!Jwt::decode("").has_value() && !Jwt::decode("a.b").has_value() && !Jwt::decode("a.b.c").has_value());
        QVERIFY(session.ownerId().isEmpty());

        // The server says where the browser should go, and the address of
        // the page that brings the person back is added to it.
        QVERIFY_THROWS_EXCEPTION(AuthError, auth.begin("myspace"));
        QVERIFY(!auth.pending());
        const QUrl page = auth.begin("google");
        QCOMPARE(page.toString(QUrl::FullyEncoded),
                 QString("https://accounts.example/o/auth?client_id=abc&state=state-1"
                         "&redirect_uri=https%3A%2F%2Fapi.vinny.io%2Fios-oauth-redirect%2F"));
        QVERIFY(auth.pending());

        // A return that this sign-in did not start is refused, and so is
        // one with no code; neither reaches the server.
        stub.forget();
        QVERIFY_THROWS_EXCEPTION(AuthError, auth.complete(QUrl("gsd://oauth-callback?code=good-code&state=someone-elses")));
        QVERIFY_THROWS_EXCEPTION(AuthError, auth.complete(QUrl("gsd://oauth-callback?state=state-1")));
        QVERIFY(stub.requests().isEmpty());
        QVERIFY(session.token().isEmpty());
        // A code the server does not take leaves the person signed out.
        auth.begin("google");
        QVERIFY_THROWS_EXCEPTION(HttpError, auth.complete(QUrl("gsd://oauth-callback?code=bad-code&state=state-1")));
        QVERIFY(session.token().isEmpty() && tokens.load().isEmpty());

        // The real return trades its code for a token, which is kept.
        auth.begin("google");
        const AuthResult signedIn = auth.complete(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QCOMPARE(signedIn.userId, QString("user1"));
        QCOMPARE(signedIn.email, QString("someone@example.com"));
        QCOMPARE(session.ownerId(), QString("user1"));
        QCOMPARE(tokens.load(), session.token());
        QVERIFY(!auth.pending());
        const StubRequest trade = stub.requests().last();
        QCOMPARE(trade.json().value("codeVerifier").toString(), QString("verifier-1"));
        QVERIFY(trade.authorization.isEmpty());

        // With more than a week to go the token is left alone.
        const QString first = session.token();
        stub.forget();
        auth.ensureFreshToken();
        QVERIFY(stub.requests().isEmpty());
        // Within the week it is traded for a new one, which is kept.
        clock = clock.addDays(8);
        auth.ensureFreshToken();
        QVERIFY(session.token() != first);
        QCOMPARE(tokens.load(), session.token());
        QCOMPARE(pocketbase.refreshes, 1);
        // The next run starts signed in, from what was kept.
        SyncSession later;
        SyncAuth again(api, tokens, later, [&] { return clock; });
        again.load();
        QCOMPARE(later.token(), session.token());

        // A server that cannot be reached, or is unwell, ends no session.
        const QString second = session.token();
        clock = clock.addDays(8);
        {
            PocketBaseApi nowhere("http://127.0.0.1:1", [&] { return session.token(); });
            SyncAuth offline(nowhere, tokens, session, [&] { return clock; });
            offline.ensureFreshToken();
            QCOMPARE(session.token(), second);
        }
        // The server refusing the token does.
        pocketbase.accepted.clear();
        auth.ensureFreshToken();
        QVERIFY(session.token().isEmpty() && tokens.load().isEmpty());

        // An answer that comes late changes nothing: the token it was for
        // is no longer the one held.
        session.set("newer");
        QVERIFY(!session.replaceIf("older", "late"));
        QCOMPARE(session.token(), QString("newer"));
        // Signing out forgets the token, here and where it was kept.
        tokens.save(sample);
        session.set(sample);
        auth.signOut();
        QVERIFY(session.token().isEmpty() && tokens.load().isEmpty());
        // What was kept and is no token is not taken for a sign-in.
        tokens.save("garbage");
        again.load();
        QCOMPARE(later.token(), second);
        SyncSession empty;
        SyncAuth fresh(api, tokens, empty, [&] { return clock; });
        fresh.load();
        QVERIFY(empty.token().isEmpty());
    }

    void theTokenIsKeptInTheKeyring() {
        QTemporaryDir dir;
        // A keyring's tool that keeps its one secret in a file beside it,
        // and notes how it was called.
        const QString tool = dir.filePath("secret-tool");
        {
            QFile script(tool);
            QVERIFY(script.open(QIODevice::WriteOnly));
            script.write("#!/bin/sh\n"
                         "here=$(dirname \"$0\")\n"
                         "echo \"$@\" >> \"$here/calls\"\n"
                         "[ -f \"$here/broken\" ] && exit 1\n"
                         "case \"$1\" in\n"
                         "  store) cat > \"$here/secret\" ;;\n"
                         "  lookup) [ -f \"$here/secret\" ] && cat \"$here/secret\" || exit 1 ;;\n"
                         "  clear) rm -f \"$here/secret\" ;;\n"
                         "esac\n");
            script.close();
            QVERIFY(script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        }
        const QString file = dir.filePath("state/sync-token");
        KeyringTokenStore keyring(file, tool);
        QCOMPARE(keyring.load(), QString());
        QVERIFY(keyring.save("a.secret.token"));
        QCOMPARE(read(dir.filePath("secret")), QByteArray("a.secret.token"));
        QCOMPARE(keyring.load(), QString("a.secret.token"));
        // With a keyring to hold it, no file is written, and the token is
        // never an argument, where another program could read it.
        QVERIFY(!QFile::exists(file));
        const QByteArray calls = read(dir.filePath("calls"));
        QVERIFY(calls.contains("store --label=GSD sync application com.gsdtaskmanager.gsd purpose sync"));
        QVERIFY(calls.contains("lookup application com.gsdtaskmanager.gsd purpose sync"));
        QVERIFY(!calls.contains("a.secret.token"));
        keyring.clear();
        QCOMPARE(keyring.load(), QString());

        // With no keyring that answers, the token is kept in a file that
        // only its owner can read.
        QVERIFY(QFile(dir.filePath("broken")).open(QIODevice::WriteOnly));
        for (const QString &program : {tool, dir.filePath("no-such-tool")}) {
            KeyringTokenStore fallback(file, program);
            QVERIFY(fallback.save("b.secret.token"));
            QCOMPARE(QFile::permissions(file), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser);
            QCOMPARE(fallback.load(), QString("b.secret.token"));
            fallback.clear();
            QVERIFY(!QFile::exists(file));
            QCOMPARE(fallback.load(), QString());
        }
        // Once the keyring answers again, the token moves into it.
        KeyringTokenStore fallback(file, tool);
        QVERIFY(fallback.save("c.secret.token"));
        QVERIFY(QFile::exists(file));
        QVERIFY(QFile::remove(dir.filePath("broken")));
        QVERIFY(keyring.save("c.secret.token"));
        QVERIFY(!QFile::exists(file));
    }

    void signingInSyncsThisDevice() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        SyncDesk desk(stub.url());
        desk.server = &pocketbase;
        const Task here = *desk.store.add([] {
            Task draft;
            draft.title = "Made on this device";
            return draft;
        }());
        {
            QMutexLocker lock(&pocketbase.mutex);
            Task there;
            there.id = "made-on-the-phone-0001";
            there.title = "Made on the phone";
            there.createdAt = there.updatedAt = pocketbase.now.addSecs(-3600);
            pocketbase.server.put(there);
        }
        SyncCoordinator &sync = *desk.sync;
        QVERIFY(sync.available());
        sync.start();
        // With no sign-in kept, nothing is asked of the server.
        QTest::qWait(100);
        QVERIFY(!sync.signedIn() && !sync.busy());
        QCOMPARE(sync.health(), QString());
        QVERIFY(stub.requests().isEmpty());
        sync.syncNow();
        QVERIFY(!sync.busy());

        // Signing in sends the browser off, to where the server says.
        sync.signIn("google");
        QVERIFY(sync.signingIn());
        QTRY_COMPARE(desk.opened.size(), 1);
        QVERIFY(desk.opened.first().toString().startsWith("https://accounts.example/o/auth?"));
        // Any other address the desktop hands over is not the return.
        sync.openUrl(QUrl("gsd://something-else?code=good-code&state=state-1"));
        sync.openUrl(QUrl("https://oauth-callback/?code=good-code&state=state-1"));
        QTest::qWait(100);
        QVERIFY(sync.signingIn() && !sync.signedIn());
        // A return the server does not take leaves the person signed out, and says so.
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=not-this-one"));
        QTRY_VERIFY(!sync.signingIn());
        QCOMPARE(sync.problem(), QString("refused"));
        QVERIFY(!sync.signedIn());

        // The browser's real return signs in, and the first sync follows
        // by itself: the phone's task comes here, and this one's goes up.
        sync.signIn("google");
        QTRY_COMPARE(desk.opened.size(), 2);
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QTRY_VERIFY(sync.signedIn());
        QCOMPARE(sync.problem(), QString());
        QCOMPARE(sync.email(), QString("someone@example.com"));
        QTRY_VERIFY(!sync.busy() && sync.lastSynced().isValid());
        QCOMPARE(sync.health(), QString("ok"));
        QCOMPARE(desk.store.tasks().size(), 2);
        QCOMPARE(sync.pending(), 0);
        QCOMPARE(desk.cleanRuns, 1);
        {
            QMutexLocker lock(&pocketbase.mutex);
            QCOMPARE(pocketbase.server.records.size(), 2);
            QVERIFY(pocketbase.server.find(here.id));
        }
        // The sign-in is kept, and the account is remembered as this device's.
        QCOMPARE(desk.tokens.load().isEmpty(), false);
        QCOMPARE(desk.store.syncOwner(), QString("user1"));

        // A change here is sent shortly after, with nothing asked for.
        Task edited = *desk.store.task(here.id);
        edited.title = "Edited on this device";
        QVERIFY(desk.store.update(edited).has_value());
        QCOMPARE(sync.pending(), 1);
        QTRY_COMPARE(sync.pending(), 0);
        QTRY_VERIFY(!sync.busy());
        {
            QMutexLocker lock(&pocketbase.mutex);
            QCOMPARE(pocketbase.server.find(here.id)->value("title").toString(), QString("Edited on this device"));
        }

        // A change on the phone arrives when the window is returned to,
        // and when asked for.
        auto phoneEdits = [&](const QString &title) {
            QMutexLocker lock(&pocketbase.mutex);
            Task theirs = *desk.store.task(here.id);
            theirs.title = title;
            theirs.updatedAt = theirs.updatedAt.addSecs(30);
            pocketbase.server.put(theirs);
        };
        phoneEdits("Edited on the phone");
        desk.clock = desk.clock.addSecs(120);
        sync.setActive(true);
        QTRY_COMPARE(desk.store.task(here.id)->title, QString("Edited on the phone"));
        sync.setActive(false);
        QTRY_VERIFY(!sync.busy());
        phoneEdits("Edited on the phone again");
        sync.syncNow();
        QVERIFY(sync.busy());
        QTRY_COMPARE(desk.store.task(here.id)->title, QString("Edited on the phone again"));
        QTRY_VERIFY(!sync.busy());
        QCOMPARE(desk.store.history().first().triggeredBy, QString("user"));
        // And, with the window in front, by itself every so often.
        phoneEdits("Edited on the phone once more");
        sync.setActive(true);
        QTRY_COMPARE(desk.store.task(here.id)->title, QString("Edited on the phone once more"));
        sync.setActive(false);
        QTRY_VERIFY(!sync.busy());

        // A server that cannot take a change is said, and so is one that
        // has given up: asking again starts those over.
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.failTaskIds << here.id;
        }
        edited = *desk.store.task(here.id);
        edited.title = "Will not go";
        QVERIFY(desk.store.update(edited).has_value());
        QTRY_VERIFY(!sync.busy() && desk.store.pendingQueue().value(0).retryCount == 1);
        const QueueItem stuck = desk.store.pendingQueue().first();
        desk.store.bumpQueueRetry(stuck.id, "HTTP 500", 1, true);
        sync.setActive(true);
        QTRY_COMPARE(sync.health(), QString("failed"));
        QCOMPARE(sync.failed(), 1);
        sync.setActive(false);
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.failTaskIds.clear();
        }
        sync.syncNow();
        QTRY_COMPARE(sync.health(), QString("ok"));
        QCOMPARE(sync.failed(), 0);
        QTRY_VERIFY(!sync.busy());

        // Signing out forgets the sign-in and keeps the tasks.
        sync.signOut();
        QVERIFY(!sync.signedIn());
        QCOMPARE(sync.email(), QString());
        QTRY_VERIFY(desk.tokens.load().isEmpty());
        QCOMPARE(desk.store.tasks().size(), 2);
        stub.forget();
        desk.store.add([] {
            Task draft;
            draft.title = "Made while signed out";
            return draft;
        }());
        QTest::qWait(150);
        QVERIFY(stub.requests().isEmpty());
    }

    void theSyncSaysHowItIsDoing() {
        PocketBaseStub pocketbase;
        auto stub = std::make_unique<StubServer>(pocketbase.handler());
        SyncDesk desk(stub->url());
        // A sign-in kept from the last run syncs at the start.
        desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        desk.store.setSetting("sync.email", "someone@example.com");
        const Task here = *desk.store.add([] {
            Task draft;
            draft.title = "Waits for the sync";
            return draft;
        }());
        SyncCoordinator &sync = *desk.sync;
        sync.start();
        QTRY_VERIFY(sync.signedIn());
        QCOMPARE(sync.email(), QString("someone@example.com"));
        QTRY_COMPARE(sync.health(), QString("ok"));
        QTRY_VERIFY(!sync.busy());
        QCOMPARE(desk.cleanRuns, 1);

        // A change that has waited more than an hour says the sync is not
        // getting through.
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.conflictTaskIds << here.id;
        }
        Task edited = *desk.store.task(here.id);
        edited.title = "Cannot get through";
        QVERIFY(desk.store.update(edited).has_value());
        QTRY_VERIFY(!sync.busy() && stub->requests().size() > 6);
        QCOMPARE(sync.health(), QString("ok"));
        desk.clock = desk.clock.addSecs(3 * 3600);
        sync.syncNow();
        QTRY_COMPARE(sync.health(), QString("stale"));
        QTRY_VERIFY(!sync.busy());

        // With the server out of reach, the app is offline and stays
        // signed in; the change still waits.
        stub.reset();
        sync.syncNow();
        QTRY_COMPARE(sync.health(), QString("offline"));
        QVERIFY(sync.signedIn());
        QCOMPARE(sync.pending(), 1);
        QTRY_VERIFY(!sync.busy());
        QCOMPARE(desk.cleanRuns, 3);
    }

    void aSessionTheServerEndsIsSaid() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        SyncDesk desk(stub.url());
        desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        const Task here = *desk.store.add([] {
            Task draft;
            draft.title = "Kept through it";
            return draft;
        }());
        SyncCoordinator &sync = *desk.sync;
        sync.start();
        QTRY_COMPARE(sync.health(), QString("ok"));
        QTRY_VERIFY(!sync.busy());

        // The server takes the token no longer. The tasks stay, signed
        // out, and nothing is deleted on the strength of what a guest sees.
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.accepted.clear();
        }
        Task edited = *desk.store.task(here.id);
        edited.title = "Edited as the session ended";
        QVERIFY(desk.store.update(edited).has_value());
        QTRY_COMPARE(sync.health(), QString("expired"));
        QVERIFY(!sync.signedIn());
        QVERIFY(desk.tokens.load().isEmpty());
        QCOMPARE(desk.store.tasks().size(), 1);
        QCOMPARE(sync.pending(), 1);

        // Signing in again sends what waited.
        sync.signIn("google");
        QTRY_COMPARE(desk.opened.size(), 1);
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QTRY_COMPARE(sync.health(), QString("ok"));
        QTRY_COMPARE(sync.pending(), 0);
        QTRY_VERIFY(!sync.busy());
        QMutexLocker lock(&pocketbase.mutex);
        QCOMPARE(pocketbase.server.find(here.id)->value("title").toString(), QString("Edited as the session ended"));
    }

    void anotherAccountAsksWhatBecomesOfTheTasks() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        auto signIn = [&](SyncDesk &desk) {
            desk.sync->signIn("google");
            QTRY_COMPARE(desk.opened.size(), 1);
            desk.opened.clear();
            desk.sync->openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
            QTRY_VERIFY(!desk.sync->signingIn());
        };
        // A device that last synced with another account, and has tasks:
        // one already sent, one changed since, one in the trash.
        auto prepare = [](SyncDesk &desk) {
            desk.store.setSyncOwner("someone-before");
            desk.store.setSyncCursor("2026-12-01 00:00:00.000Z");
            for (const QString &title : {QString("Sent before"), QString("Changed since"), QString("Deleted since")}) {
                Task draft;
                draft.title = title;
                desk.store.add(draft);
            }
            for (const QueueItem &item : desk.store.pendingQueue())
                if (item.payload->title == "Sent before")
                    desk.store.markQueueItemDone(item.id);
                else if (item.payload->title == "Deleted since")
                    desk.store.remove(item.taskId);
        };

        {
            // Kept: the tasks go to the new account, the sent one too.
            SyncDesk desk(stub.url());
            prepare(desk);
            desk.sync->start();
            signIn(desk);
            QVERIFY(desk.sync->asking());
            QVERIFY(!desk.sync->signedIn());
            QCOMPARE(desk.sync->localTasks(), 2);
            QCOMPARE(desk.sync->email(), QString("someone@example.com"));
            // Nothing syncs before the person has said.
            stub.forget();
            desk.sync->syncNow();
            QTest::qWait(150);
            QVERIFY(stub.requests().isEmpty());
            desk.sync->answer("keep");
            QVERIFY(desk.sync->signedIn() && !desk.sync->asking());
            QTRY_VERIFY(!desk.sync->busy() && desk.sync->health() == "ok");
            QCOMPARE(desk.store.tasks().size(), 2);
            QCOMPARE(desk.store.syncOwner(), QString("user1"));
            QMutexLocker lock(&pocketbase.mutex);
            QCOMPARE(pocketbase.server.records.size(), 2);
            pocketbase.server.records.clear();
        }
        {
            // The question outlives the app: asked again at the next start,
            // from the sign-in that was kept, with nothing synced meanwhile.
            MemoryTokenStore kept;
            {
                SyncDesk desk(stub.url());
                prepare(desk);
                desk.sync->start();
                signIn(desk);
                QVERIFY(desk.sync->asking());
                kept.save(desk.tokens.load());
            }
            SyncDesk desk(stub.url());
            prepare(desk);
            desk.tokens.save(kept.load());
            desk.store.setSetting("sync.session", "1");
            stub.forget();
            desk.sync->start();
            QTRY_VERIFY(desk.sync->asking());
            QVERIFY(stub.requests().isEmpty());
            // Started fresh: the tasks leave this device, the trash too,
            // and the new account's come in their place.
            {
                QMutexLocker lock(&pocketbase.mutex);
                Task theirs;
                theirs.id = "in-the-new-account-01";
                theirs.title = "In the new account";
                theirs.createdAt = theirs.updatedAt = pocketbase.now.addSecs(-3600);
                pocketbase.server.put(theirs);
            }
            desk.sync->answer("fresh");
            QVERIFY(desk.sync->signedIn());
            QTRY_VERIFY(!desk.sync->busy() && desk.sync->health() == "ok");
            QCOMPARE(desk.store.tasks().size(), 1);
            QCOMPARE(desk.store.tasks().first().title, QString("In the new account"));
            QVERIFY(desk.store.trashed().isEmpty());
            QMutexLocker lock(&pocketbase.mutex);
            QCOMPARE(pocketbase.server.records.size(), 1);
            pocketbase.server.records.clear();
        }
        {
            // Called off: signed out again, with everything as it was.
            SyncDesk desk(stub.url());
            prepare(desk);
            desk.sync->start();
            signIn(desk);
            QVERIFY(desk.sync->asking());
            desk.sync->answer("cancel");
            QVERIFY(!desk.sync->asking() && !desk.sync->signedIn());
            QTRY_VERIFY(desk.tokens.load().isEmpty());
            QCOMPARE(desk.store.tasks().size(), 2);
            QCOMPARE(desk.store.syncOwner(), QString("someone-before"));
            QMutexLocker lock(&pocketbase.mutex);
            QVERIFY(pocketbase.server.records.isEmpty());
        }
        {
            // With no tasks here there is nothing to ask about.
            SyncDesk desk(stub.url());
            desk.store.setSyncOwner("someone-before");
            desk.store.setSyncCursor("2026-12-01 00:00:00.000Z");
            desk.sync->start();
            signIn(desk);
            QVERIFY(!desk.sync->asking());
            QVERIFY(desk.sync->signedIn());
            QCOMPARE(desk.store.syncOwner(), QString("user1"));
            QTRY_VERIFY(!desk.sync->busy() && desk.sync->health() == "ok");
        }
    }

    void aDeleteMadeSignedOutStaysHere() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        SyncDesk desk(stub.url());
        const Task kept = *desk.store.add([] {
            Task draft;
            draft.title = "On the server";
            return draft;
        }());
        auto signIn = [&] {
            desk.sync->signIn("google");
            QTRY_COMPARE(desk.opened.size(), 1);
            desk.opened.clear();
            desk.sync->openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
            QTRY_VERIFY(desk.sync->signedIn());
            QTRY_VERIFY(!desk.sync->busy() && desk.sync->health() == "ok");
        };
        desk.sync->start();
        signIn();
        desk.sync->signOut();
        // Deleted while signed out: the next sign-in does not carry the
        // delete to the server, and the server's copy comes back.
        QVERIFY(desk.store.remove(kept.id));
        signIn();
        QVERIFY(desk.store.task(kept.id).has_value());
        QVERIFY(desk.store.trashed().isEmpty());
        QMutexLocker lock(&pocketbase.mutex);
        QVERIFY(pocketbase.server.find(kept.id));
    }

    void theKeyringIsOnlyAskedAfterASignIn() {
        struct CountingTokens : MemoryTokenStore {
            int loads = 0;
            QString load() override {
                ++loads;
                return MemoryTokenStore::load();
            }
        } tokens;
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        tokens.save(pocketbase.issue());
        auto started = [&](TaskStore &store) {
            SyncCoordinator::Options options;
            options.baseUrl = stub.url();
            options.tokens = &tokens;
            options.realtime = false;
            SyncCoordinator sync(&store, options);
            sync.start();
            QTest::qWait(100);
            return sync.signedIn();
        };
        // Someone who never signed in is never asked to unlock a keyring.
        TaskStore never(":memory:");
        QVERIFY(!started(never));
        QCOMPARE(tokens.loads, 0);
        QVERIFY(stub.requests().isEmpty());
        // After a sign-in, the next start reads what was kept.
        TaskStore before(":memory:");
        before.setSetting("sync.session", "1");
        QVERIFY(started(before));
        QCOMPARE(tokens.loads, 1);
    }

    void aFileOfTheUsersChoosingNeverSyncs() {
        TaskStore store(":memory:");
        SyncCoordinator sync(&store, SyncCoordinator::Options());
        QVERIFY(!sync.available());
        sync.start();
        sync.signIn("google");
        sync.syncNow();
        sync.signOut();
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QVERIFY(!sync.signingIn() && !sync.signedIn() && !sync.busy());
        QCOMPARE(sync.health(), QString());
    }

    void closingStopsASyncUnderWay() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        QElapsedTimer timer;
        {
            SyncDesk desk(stub.url());
            desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
            desk.store.setSyncOwner("user1");
            for (int i = 0; i < 40; ++i) {
                Task draft;
                draft.title = QString("Task %1").arg(i);
                desk.store.add(draft);
            }
            // A server that takes its time over each answer.
            {
                QMutexLocker lock(&pocketbase.mutex);
                pocketbase.holdMs = 50;
            }
            desk.sync->start();
            QTRY_VERIFY(desk.sync->busy());
            QTRY_VERIFY(stub.requests().size() >= 3);
            timer.start();
        }
        // The app does not wait for forty slow answers to close.
        QVERIFY(timer.elapsed() < 1500);
        QMutexLocker lock(&pocketbase.mutex);
        QVERIFY(pocketbase.server.records.size() < 40);
    }

    void theSyncSendsWhatAnotherRunWrote() {
        QTemporaryDir dir;
        const QString file = dir.filePath("gsd.sqlite");
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        SyncDesk desk(stub.url(), false, 600000, file);
        desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        Task draft;
        draft.title = "Made in the window";
        const QString picked = desk.store.add(draft)->id;
        draft.title = "Read this later";
        const QString saved = desk.store.add(draft)->id;
        desk.sync->start();
        QTRY_COMPARE(desk.cleanRuns, 1);

        // `gsd add`, `gsd today add` and `gsd move ... saved` with the window
        // up: each is a store of its own on the same file.
        QString added;
        {
            TaskStore terminal(file, [&] { return desk.clock = desk.clock.addMSecs(1); });
            draft.title = "Added in the terminal";
            added = terminal.add(draft)->id;
            QVERIFY(terminal.setFocus(picked, QStringLiteral("2026-12-24"), 1));
            QVERIFY(terminal.moveToSaved(saved));
        }
        desk.sync->syncNow();
        QTRY_COMPARE(desk.cleanRuns, 2);

        {
            QMutexLocker lock(&pocketbase.mutex);
            QVERIFY(pocketbase.server.find(added));
            QCOMPARE(pocketbase.server.find(picked)->value("focus_rank").toInt(), 1);
            QVERIFY(!pocketbase.server.find(saved)->value("saved_at").toString().isEmpty());
        }
        // And the next start, which takes the file's word, still has them.
        TaskStore next(file, [&] { return desk.clock; });
        QCOMPARE(next.tasks().size(), 3);
        QCOMPARE(next.task(picked)->focusRank, std::optional<int>(1));
        QVERIFY(next.task(saved)->savedAt.isValid());
    }

    void aTaskAddedElsewhereDuringASyncIsSent() {
        QTemporaryDir dir;
        const QString file = dir.filePath("gsd.sqlite");
        QString added;
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        SyncDesk desk(stub.url(), false, 600000, file);
        desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        desk.sync->start();
        QTRY_COMPARE(desk.cleanRuns, 1);

        // It lands while the run waits for the server's first listing.
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.onList = [&] {
                if (!added.isEmpty())
                    return;
                TaskStore terminal(file, [] { return QDateTime::fromString("2026-12-24T12:30:00.000Z", Qt::ISODateWithMs); });
                Task draft;
                draft.title = "Added in the terminal";
                added = terminal.add(draft)->id;
            };
        }
        desk.sync->syncNow();
        QTRY_COMPARE(desk.cleanRuns, 2);
        QMutexLocker lock(&pocketbase.mutex);
        QVERIFY(!added.isEmpty());
        QVERIFY(pocketbase.server.find(added));
    }

    void aFileThatWillNotReadAgainStopsTheSync() {
        QTemporaryDir dir;
        const QString file = dir.filePath("gsd.sqlite");
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        SyncDesk desk(stub.url(), false, 600000, file);
        desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        desk.sync->start();
        QTRY_COMPARE(desk.cleanRuns, 1);
        Task draft;
        draft.title = "Waits to be sent";
        const QString waiting = desk.store.add(draft)->id;
        {
            QSqlDatabase other = QSqlDatabase::addDatabase("QSQLITE", "breaks-the-file");
            other.setDatabaseName(file);
            QVERIFY(other.open());
            QVERIFY(QSqlQuery(other).exec("ALTER TABLE archived_tasks RENAME TO elsewhere"));
            other.close();
        }
        QSqlDatabase::removeDatabase("breaks-the-file");

        // Tasks it cannot vouch for are not synced, and none of them is lost.
        desk.sync->syncNow();
        QTRY_VERIFY(!desk.sync->busy());
        QCOMPARE(desk.cleanRuns, 1);
        QCOMPARE(desk.sync->health(), QString("error"));
        QCOMPARE(desk.store.pendingQueue().size(), 1);
        QVERIFY(desk.store.task(waiting));
        QMutexLocker lock(&pocketbase.mutex);
        QVERIFY(!pocketbase.server.find(waiting));
    }

    void theWindowShowsWhatAnotherRunWrote() {
        QTemporaryDir dir;
        const QString file = dir.filePath("gsd.sqlite");
        QDateTime clock = QDateTime::fromString("2026-12-24T12:00:00.000Z", Qt::ISODateWithMs);
        auto tick = [&] { return clock = clock.addMSecs(1); };
        TaskStore store(file, tick);
        Backend backend(&store);
        QCOMPARE(backend.capture("Write the report"), QString());
        QCOMPARE(backend.capture("Water the plants"), QString());
        const QString report = store.tasks().at(0).id;
        const QString plants = store.tasks().at(1).id;
        backend.toggleCompleted(plants);
        backend.moveToQuadrant(report, 1);

        QString added;
        {
            TaskStore terminal(file, tick);
            Task draft;
            draft.title = "Added in the terminal";
            added = terminal.add(draft)->id;
            QVERIFY(terminal.setCompleted(report, true));
        }
        QTRY_VERIFY(store.task(added));
        QVERIFY(store.task(report)->completed);

        // An undo step that remembers the report as it was would open it
        // again, so it is gone. The one for the plants still works.
        while (backend.canUndo())
            backend.undo();
        QVERIFY(store.task(report)->completed);
        QVERIFY(store.task(added));
        QVERIFY(!store.task(plants));
    }

    void aStreamIsReadAnEventAtATime() {
        SseParser parser;
        auto feed = [&](const QStringList &lines) {
            QList<SseEvent> events;
            for (const QString &line : lines)
                if (const auto event = parser.feedLine(line))
                    events << *event;
            return events;
        };
        // The server's first word names the stream.
        QList<SseEvent> events = feed({"id:abc", "event:PB_CONNECT", "data:{\"clientId\":\"abc\"}", ""});
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.first().id, QString("abc"));
        QCOMPARE(events.first().event, QString("PB_CONNECT"));
        QCOMPARE(SseParser::clientId(events.first()), QString("abc"));
        // A space after the colon is not part of the value, and only one is taken.
        events = feed({"event: tasks", "data:  {\"action\":\"create\"}", ""});
        QCOMPARE(events.first().event, QString("tasks"));
        QCOMPARE(events.first().data, QString(" {\"action\":\"create\"}"));
        // Several data lines are one text; nothing is carried into the next event.
        events = feed({"data:one", "data:two", "", "data:three", ""});
        QCOMPARE(events.size(), 2);
        QCOMPARE(events.first().data, QString("one\ntwo"));
        QCOMPARE(events.first().event, QString());
        QCOMPARE(events.last().data, QString("three"));
        // A comment keeps the stream alive and is no event; neither is an
        // empty line by itself, a line with no colon, or a field unknown here.
        QVERIFY(feed({": ping", "", "", "nonsense", "retry: 3000", ""}).isEmpty());
        // What is no client id is none.
        QVERIFY(SseParser::clientId({"", "PB_CONNECT", "not json"}).isEmpty());
        QVERIFY(SseParser::clientId({"", "PB_CONNECT", "{\"clientId\":\"\"}"}).isEmpty());
    }

    void whatTheStreamSaysIsAppliedAsAPullWouldBe() {
        SyncBench b;
        const QString device = b.store.deviceId();
        int announced = 0;
        connect(&b.store, &TaskStore::changed, this, [&] { ++announced; });
        auto record = [&](const Task &task, const QString &from = "phone", const QString &owner = "user1") {
            return WireMapper::push(task, from, owner, 15);
        };
        auto apply = [&](const QString &action, const QJsonObject &wire) {
            return applyRealtimeEvent(b.store, action, wire, "user1", b.clock);
        };
        Task theirs;
        theirs.id = "made-on-the-phone-0001";
        theirs.title = "Made on the phone";
        theirs.createdAt = theirs.updatedAt = b.clock.addSecs(-60);

        // A record of another account's is not for this device, whatever it says.
        QCOMPARE(apply("create", record(theirs, "phone", "someone-else")), QString());
        // Nor is one this device wrote itself, an action unknown here, or
        // a record that does not say which task it is.
        QCOMPARE(apply("create", record(theirs, device)), QString());
        QCOMPARE(apply("rename", record(theirs)), QString());
        QJsonObject nameless = record(theirs);
        nameless.remove("task_id");
        QCOMPARE(apply("create", nameless), QString());
        QVERIFY(b.store.tasks().isEmpty());

        // A task made elsewhere lands as it was stamped there, with
        // nothing queued and nothing said: saying so is the caller's.
        QCOMPARE(apply("create", record(theirs)), theirs.id);
        QCOMPARE(b.store.task(theirs.id)->updatedAt, theirs.updatedAt);
        QVERIFY(b.store.pendingQueue().isEmpty());
        QCOMPARE(announced, 0);
        // A record with no owner named is taken on the server's word.
        Task ownerless = theirs;
        ownerless.id = "made-on-the-phone-0002";
        QCOMPARE(apply("create", record(ownerless, "phone", "")), ownerless.id);

        // The newer write wins, and only the newer. What is this device's
        // own stays: here, that it has reminded.
        QVERIFY(b.store.markReminderSent(theirs.id));
        Task edited = theirs;
        edited.title = "Edited on the phone";
        QCOMPARE(apply("update", record(edited)), QString());
        edited.updatedAt = theirs.updatedAt.addSecs(-10);
        QCOMPARE(apply("update", record(edited)), QString());
        QCOMPARE(b.store.task(theirs.id)->title, QString("Made on the phone"));
        edited.updatedAt = theirs.updatedAt.addSecs(10);
        QCOMPARE(apply("update", record(edited)), theirs.id);
        QCOMPARE(b.store.task(theirs.id)->title, QString("Edited on the phone"));
        QVERIFY(b.store.task(theirs.id)->notificationSent);
        // A stamp from the far future is taken in at five minutes ahead,
        // and does not overrule a change that waits here.
        Task skewed = edited;
        skewed.title = "From a broken clock";
        skewed.updatedAt = QDateTime::fromString("2099-01-01T00:00:00.000Z", Qt::ISODateWithMs);
        QVERIFY(b.store.enqueueUpdate(*b.store.task(theirs.id)));
        QCOMPARE(apply("update", record(skewed)), QString());
        b.store.markQueueItemDone(b.store.pendingQueue().first().id);
        QCOMPARE(apply("update", record(skewed)), theirs.id);
        QCOMPARE(b.store.task(theirs.id)->updatedAt, b.clock.addSecs(300));

        // Deleted here, with the delete still to send: an edit elsewhere
        // does not bring it back through the stream.
        b.wait(600);
        QVERIFY(b.store.remove(ownerless.id));
        Task late = ownerless;
        late.updatedAt = b.clock.addSecs(60);
        QCOMPARE(apply("update", record(late)), QString());
        QCOMPARE(b.store.trashed().size(), 1);
        // Once the delete is sent, what is put away stays away unless
        // edited strictly since.
        b.store.markQueueItemDone(b.store.pendingQueue().first().id);
        late.updatedAt = b.clock;
        QCOMPARE(apply("update", record(late)), QString());
        QCOMPARE(b.store.trashed().size(), 1);
        late.updatedAt = b.clock.addMSecs(1);
        late.title = "Taken up again on the phone";
        QCOMPARE(apply("update", record(late)), ownerless.id);
        QVERIFY(b.store.trashed().isEmpty());
        QCOMPARE(b.store.task(ownerless.id)->title, QString("Taken up again on the phone"));

        // A delete elsewhere is held off by any change that waits for the
        // task here, sent or given up on, and otherwise removes it for
        // good: the device that deleted it has it in its trash.
        QVERIFY(b.store.enqueueUpdate(*b.store.task(ownerless.id)));
        QCOMPARE(apply("delete", record(late, device)), QString());
        b.store.bumpQueueRetry(b.store.pendingQueue().first().id, "HTTP 500", 1, true);
        QCOMPARE(apply("delete", record(late)), QString());
        QVERIFY(b.store.task(ownerless.id).has_value());
        b.store.requeueFailed();
        b.store.markQueueItemDone(b.store.pendingQueue().first().id);
        // A delete says which device last wrote the task, not which
        // deleted it, so one that names this device still counts.
        QCOMPARE(apply("delete", record(late, device)), ownerless.id);
        QVERIFY(!b.store.task(ownerless.id).has_value());
        QVERIFY(b.store.trashed().isEmpty());
        QCOMPARE(apply("delete", record(late)), QString());
    }

    void theServerSaysAtOnceWhatAnotherDeviceChanged() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        stub.streaming = true;
        // A sync that asks by itself only every ten minutes, so that what
        // arrives here arrives by the stream.
        SyncDesk desk(stub.url(), true, 600000);
        const QString token = pocketbase.issue();
        desk.tokens.save(token);
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        SyncCoordinator &sync = *desk.sync;
        QStringList changed;
        connect(&desk.store, &TaskStore::remoteChanged, this, [&](const QStringList &ids) { changed += ids; });
        auto listings = [&] {
            int count = 0;
            for (const StubRequest &request : stub.requests())
                count += request.path == "/api/collections/tasks/records" ? 1 : 0;
            return count;
        };
        auto frame = [](const QString &action, const Task &task, const QString &from = "phone") {
            return "event:tasks\ndata:"
                   + QJsonDocument(QJsonObject{{"action", action}, {"record", WireMapper::push(task, from, "user1", 15)}})
                         .toJson(QJsonDocument::Compact)
                   + "\n\n";
        };
        sync.start();
        QTRY_VERIFY(sync.signedIn());
        QTRY_VERIFY(!sync.busy() && sync.health() == "ok");
        // With the window out of sight, nothing listens.
        QTest::qWait(60);
        QCOMPARE(stub.opened(), 0);

        // In front, the stream is opened with no sign-in, subscribed to
        // the tasks with it, and only then does the sync run, so nothing
        // changes unseen between the two.
        stub.forget();
        sync.setActive(true);
        QTRY_COMPARE(stub.streams(), 1);
        QTRY_VERIFY(listings() >= 2 && !sync.busy());
        const QList<StubRequest> first = stub.requests();
        QCOMPARE(first[0].verb + " " + first[0].path.toUtf8(), QByteArray("GET /api/realtime"));
        QVERIFY(first[0].authorization.isEmpty());
        QCOMPARE(first[1].verb + " " + first[1].path.toUtf8(), QByteArray("POST /api/realtime"));
        QCOMPARE(first[1].authorization, token.toUtf8());
        QCOMPARE(first[1].json().value("clientId").toString(), QString("stream-1"));
        QCOMPARE(first[1].json().value("subscriptions").toArray(), QJsonArray{"tasks"});
        QCOMPARE(first[2].path, QString("/api/gsd/e2ee/vault"));
        QCOMPARE(first[3].path, QString("/api/collections/tasks/records"));

        // A task made on the phone is here the moment the server says so,
        // with no listing asked for, and the window is told.
        stub.forget();
        Task theirs;
        theirs.id = "made-on-the-phone-0001";
        theirs.title = "Made on the phone";
        theirs.createdAt = theirs.updatedAt = desk.clock.addSecs(-5);
        stub.push(frame("create", theirs));
        QTRY_VERIFY(desk.store.task(theirs.id).has_value());
        QCOMPARE(changed, QStringList{theirs.id});
        // The server's keeping the stream alive is no event, and an event
        // may come in pieces.
        theirs.title = "Edited on the phone";
        theirs.updatedAt = theirs.updatedAt.addSecs(1);
        const QByteArray pieces = frame("update", theirs);
        stub.push(": ping\n\n" + pieces.left(30));
        QTest::qWait(30);
        QCOMPARE(desk.store.task(theirs.id)->title, QString("Made on the phone"));
        stub.push(pieces.mid(30));
        QTRY_COMPARE(desk.store.task(theirs.id)->title, QString("Edited on the phone"));
        // What this device wrote itself comes back as an echo, and is left.
        Task echo = theirs;
        echo.title = "An echo";
        echo.updatedAt = theirs.updatedAt.addSecs(1);
        stub.push(frame("update", echo, desk.store.deviceId()));
        // And a delete on the phone removes the task here.
        Task other = theirs;
        other.id = "made-on-the-phone-0002";
        stub.push(frame("create", other) + frame("delete", other));
        stub.push(frame("delete", theirs));
        QTRY_VERIFY(!desk.store.task(theirs.id).has_value());
        QVERIFY(desk.store.tasks().isEmpty() && desk.store.trashed().isEmpty());
        QCOMPARE(listings(), 0);
        QVERIFY(desk.store.pendingQueue().isEmpty());

        // A change made here is sent, and the server's word of it, which
        // arrives while the sending is still under way, brings no second
        // sync with it.
        stub.forget();
        const int runsBefore = desk.cleanRuns;
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.holdMs = 40;
        }
        const QString mine = desk.store.add([] {
            Task draft;
            draft.title = "Made here";
            return draft;
        }())->id;
        QTRY_VERIFY(sync.busy());
        stub.push(frame("create", *desk.store.task(mine), desk.store.deviceId()));
        stub.push(frame("delete", other));
        QTRY_VERIFY(!sync.busy() && desk.store.pendingQueue().isEmpty());
        QTest::qWait(80);
        QCOMPARE(desk.cleanRuns, runsBefore + 1);
        // What another device changed meanwhile is not applied in the
        // middle of a run: the run after it brings it.
        Task meanwhile = *desk.store.task(mine);
        meanwhile.title = "Edited on the phone meanwhile";
        meanwhile.updatedAt = meanwhile.updatedAt.addSecs(5);
        sync.syncNow();
        QTRY_VERIFY(sync.busy());
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.put(meanwhile);
        }
        stub.push(frame("update", meanwhile));
        QTRY_COMPARE(desk.store.task(mine)->title, QString("Edited on the phone meanwhile"));
        QTRY_VERIFY(!sync.busy());
        QCOMPARE(desk.cleanRuns, runsBefore + 3);
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.holdMs = 0;
        }

        // A stream that ends is opened again by itself, and a sync brings
        // what was missed while it was down.
        {
            QMutexLocker lock(&pocketbase.mutex);
            Task missed;
            missed.id = "missed-while-down-001";
            missed.title = "Missed while the stream was down";
            missed.createdAt = missed.updatedAt = desk.clock.addSecs(-1);
            pocketbase.server.put(missed);
        }
        stub.dropStreams();
        QTRY_COMPARE(stub.opened(), 2);
        QTRY_VERIFY(desk.store.task("missed-while-down-001").has_value());
        QTRY_VERIFY(!sync.busy());
        QCOMPARE(stub.streams(), 1);
        // One that ends as soon as it is up, over and over, is tried a
        // little later each time, not at once for ever.
        QElapsedTimer flapping;
        flapping.start();
        for (int opened = 3; opened <= 5; ++opened) {
            QTRY_COMPARE(stub.streams(), 1);
            stub.dropStreams();
            QTRY_COMPARE(stub.opened(), opened);
        }
        QVERIFY2(flapping.elapsed() >= 20 + 40 + 80, qPrintable(QString::number(flapping.elapsed())));
        QTRY_COMPARE(stub.streams(), 1);
        QTRY_VERIFY(!sync.busy());

        // The network coming back opens a new stream at once: the old one
        // may be dead without knowing it.
        sync.networkRegained();
        QTRY_COMPARE(stub.opened(), 6);
        QTRY_COMPARE(stub.streams(), 1);
        QTRY_VERIFY(!sync.busy());

        // The window left, the stream stays a while, so moving between
        // windows does not open and close it, and then it is closed.
        sync.setActive(false);
        sync.setActive(true);
        sync.setActive(false);
        QTest::qWait(40);
        QCOMPARE(stub.streams(), 1);
        QCOMPARE(stub.opened(), 6);
        QTRY_COMPARE(stub.streams(), 0);
        QTest::qWait(80);
        QCOMPARE(stub.opened(), 6);
        // Back in front, it listens again.
        sync.setActive(true);
        QTRY_COMPARE(stub.streams(), 1);
        QTRY_VERIFY(!sync.busy());
        // Signed out, it does not, and does not try to.
        sync.signOut();
        QTRY_COMPARE(stub.streams(), 0);
        QTest::qWait(120);
        QCOMPARE(stub.opened(), 7);
    }

    void withNoStreamTheSyncGoesOnAsBefore() {
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        // A server, or something in front of it, that offers no stream.
        SyncDesk desk(stub.url(), true, 600000);
        desk.tokens.save(pocketbase.issue());
        desk.store.setSetting("sync.session", "1");
        desk.store.setSyncOwner("user1");
        {
            QMutexLocker lock(&pocketbase.mutex);
            Task theirs;
            theirs.id = "made-on-the-phone-0001";
            theirs.title = "Made on the phone";
            theirs.createdAt = theirs.updatedAt = desk.clock.addSecs(-60);
            pocketbase.server.put(theirs);
        }
        auto tries = [&] {
            int count = 0;
            for (const StubRequest &request : stub.requests())
                count += request.path == "/api/realtime" ? 1 : 0;
            return count;
        };
        desk.sync->setActive(true);
        desk.sync->start();
        // The sync that waited for the stream goes without it.
        QTRY_VERIFY(desk.store.task("made-on-the-phone-0001").has_value());
        QTRY_COMPARE(desk.sync->health(), QString("ok"));
        // The stream is tried again, each time after a longer wait, and
        // those tries do not each bring a sync with them.
        QTRY_VERIFY(tries() >= 3);
        QTest::qWait(250);
        QVERIFY(tries() <= 6);
        QCOMPARE(desk.cleanRuns, 1);
        // A stream the server opens and then cannot subscribe is no stream.
        stub.streaming = true;
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.refuseSubscriptions = true;
        }
        desk.sync->networkRegained();
        QTRY_VERIFY(stub.opened() >= 1);
        QTRY_COMPARE(stub.streams(), 0);
        QTRY_VERIFY(!desk.sync->busy());
        QCOMPARE(desk.sync->health(), QString("ok"));
    }

    void anEstimateIsMinutesUpToAWeek() {
        English english;
        TaskStore store(":memory:");
        Backend backend(&store);
        QCOMPARE(backend.capture("Paint the fence"), QString());
        const QString id = backend.selectedId();
        QCOMPARE(backend.task(id).value("estimate").toString(), QString());
        QVERIFY(!backend.task(id).value("timed").toBool());

        QCOMPARE(saveWith(backend, id, {{"estimate", " 90 "}}), QString());
        QCOMPARE(store.task(id)->estimatedMinutes, std::optional<int>(90));
        QCOMPARE(backend.task(id).value("estimate").toString(), QString("90"));
        for (const QString &bad : {QString("0"), QString("10081"), QString("-5"), QString("an hour"), QString("1.5")})
            QVERIFY2(saveWith(backend, id, {{"estimate", bad}}).contains("1 to 10,080 minutes"), qPrintable(bad));
        QCOMPARE(store.task(id)->estimatedMinutes, std::optional<int>(90));
        QCOMPARE(saveWith(backend, id, {{"estimate", "10080"}}), QString());
        // A draft that says nothing of it leaves it be; an empty one clears it.
        QVariantMap bare = backend.task(id);
        bare.remove("estimate");
        QCOMPARE(backend.save(id, bare), QString());
        QCOMPARE(store.task(id)->estimatedMinutes, std::optional<int>(10080));
        QCOMPARE(saveWith(backend, id, {{"estimate", ""}}), QString());
        QVERIFY(!store.task(id)->estimatedMinutes.has_value());
    }

    void aStoreThatWillNotOpenIsSaid() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("gsd.sqlite"), "this is not a database, and it is long enough to be read as one"));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("^gsd: "));
        TaskStore store(dir.filePath("gsd.sqlite"));
        QVERIFY(!store.isOpen());
        Backend backend(&store);
        QVERIFY(!backend.storeProblem().isEmpty());
        QVERIFY(!backend.capture("Lost?").isEmpty());
        QCOMPARE(backend.taskCount(), 0);
    }

    void captureParserMatchesTheSharedCorpus() {
        // The same file the web, iOS and Android suites run, so the four
        // parsers cannot drift apart unnoticed.
        const QJsonArray cases = readCatalog(QFINDTESTDATA("fixtures/cross-platform/capture-parser-corpus.json"))
                                     .value("cases").toArray();
        QCOMPARE(cases.size(), 40);
        QStringList problems;
        for (const QJsonValue &entry : cases) {
            const QJsonObject expect = entry.toObject().value("expect").toObject();
            const ParsedCapture parsed = CaptureParser::parse(entry.toObject().value("input").toString());
            const QJsonObject got{{"title", parsed.title},
                                  {"urgent", parsed.urgent},
                                  {"important", parsed.important},
                                  {"tags", QJsonArray::fromStringList(parsed.tags)},
                                  {"urls", QJsonArray::fromStringList(parsed.urls)}};
            if (got != expect)
                problems << entry.toObject().value("name").toString() + ": got "
                                + QJsonDocument(got).toJson(QJsonDocument::Compact);
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void quadrantsDeriveFromTheFlags() {
        QCOMPARE(quadrantFor(true, true), Quadrant::DoFirst);
        QCOMPARE(quadrantFor(false, true), Quadrant::Schedule);
        QCOMPARE(quadrantFor(true, false), Quadrant::Delegate);
        QCOMPARE(quadrantFor(false, false), Quadrant::Eliminate);
        QCOMPARE(quadrantId(Quadrant::Delegate), QString("urgent-not-important"));
        for (Quadrant quadrant : {Quadrant::DoFirst, Quadrant::Schedule, Quadrant::Delegate, Quadrant::Eliminate})
            QCOMPARE(quadrantFor(quadrantUrgent(quadrant), quadrantImportant(quadrant)), quadrant);
    }

    void tasksRoundTripThroughTheSharedBackups() {
        // Every task the other clients' backups hold reads here, and writes
        // back with nothing lost. The files also carry two keys this client
        // derives rather than stores.
        int seen = 0;
        for (const QString name : {"web-backup-2.1.0.json", "ios-backup-export.json", "web-top-three-2.2.0.json",
                                   "web-saved-14.2.0.json"}) {
            const QJsonObject backup = readCatalog(QFINDTESTDATA("fixtures/cross-platform/" + name));
            for (const QString store : {"tasks", "archivedTasks", "deletedTasks"}) {
                for (const QJsonValue &entry : backup.value(store).toArray()) {
                    QJsonObject row = entry.toObject();
                    const auto task = Task::fromJson(row);
                    QVERIFY2(task.has_value(), qPrintable(name + ": " + row.value("id").toString()));
                    QCOMPARE(quadrantId(task->quadrant()), row.value("quadrant").toString());
                    for (const QString derived : {"quadrant", "timeSpent", "archivedAt", "deletedAt"})
                        row.remove(derived);
                    const QJsonObject written = task->toJson();
                    for (auto it = row.begin(); it != row.end(); ++it)
                        QVERIFY2(written.value(it.key()) == it.value(),
                                 qPrintable(name + ": " + task->id + ": " + it.key()));
                    ++seen;
                }
            }
        }
        QVERIFY(seen >= 12);
    }

    void aRowThatIsNotATaskIsRefused() {
        const QJsonObject good{{"id", "abcd"}, {"title", "T"}, {"urgent", true}, {"important", false},
                               {"createdAt", "2026-08-01T09:00:00.000Z"}, {"updatedAt", "2026-08-01T04:00:00.000-05:00"}};
        const auto task = Task::fromJson(good);
        QVERIFY(task.has_value());
        QCOMPARE(isoDate(task->updatedAt), QString("2026-08-01T09:00:00.000Z"));
        QCOMPARE(task->recurrence, QString("none"));
        QVERIFY(task->notificationEnabled);

        for (const QString missing : {"id", "title", "urgent", "important", "createdAt", "updatedAt"}) {
            QJsonObject row = good;
            row.remove(missing);
            QVERIFY2(!Task::fromJson(row).has_value(), qPrintable(missing));
        }
        QJsonObject row = good;
        row["urgent"] = "yes";
        QVERIFY(!Task::fromJson(row).has_value());
        row = good;
        row["createdAt"] = "2026-08-01T09:00:00"; // no zone: a different instant on every device
        QVERIFY(!Task::fromJson(row).has_value());
        row = good;
        row["recurrence"] = "yearly";
        QVERIFY(!Task::fromJson(row).has_value());
        row = good;
        row["dueDate"] = QJsonValue::Null; // a null is an unset date
        QVERIFY(Task::fromJson(row).has_value());
    }

    void idsUseTheNanoidAlphabet() {
        static const QRegularExpression alphabet("^[A-Za-z0-9_-]{21}$");
        QSet<QString> ids;
        for (int i = 0; i < 500; ++i) {
            const QString id = newId();
            QVERIFY(alphabet.match(id).hasMatch());
            ids << id;
        }
        QCOMPARE(ids.size(), 500);
        QCOMPARE(newId(8).size(), 8);
    }

    void validatorHoldsTheSharedLimits() {
        Task task;
        task.id = newId();
        task.title = "Fine";
        QVERIFY(TaskValidator::problem(task).isEmpty());
        task.title = QString(81, 'x');
        QVERIFY(!TaskValidator::problem(task).isEmpty());
        task.title = "";
        QVERIFY(!TaskValidator::problem(task).isEmpty());
        task.title = "Fine";
        task.description = QString(601, 'x');
        QVERIFY(!TaskValidator::problem(task).isEmpty());
        task.description.clear();
        task.tags = QStringList(21, "t");
        QVERIFY(!TaskValidator::problem(task).isEmpty());
        QCOMPARE(TaskValidator::normalizeTags({" Work ", "work", "", "Home"}), QStringList({"work", "home"}));
    }

    void storeStampsEveryWriteFromItsClock() {
        QDateTime clock = QDateTime::fromString("2026-12-24T10:00:00.123Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock; });
        QVERIFY2(store.isOpen(), qPrintable(store.error()));

        Task draft;
        draft.title = "Ship it";
        draft.urgent = true;
        draft.tags = {" Work ", "work"};
        const auto added = store.add(draft);
        QVERIFY(added.has_value());
        QCOMPARE(added->id.size(), 21);
        QCOMPARE(added->tags, QStringList{"work"});
        QCOMPARE(isoDate(added->createdAt), QString("2026-12-24T10:00:00.123Z"));
        QCOMPARE(added->updatedAt, added->createdAt);

        clock = clock.addSecs(60);
        const auto done = store.setCompleted(added->id, true);
        QVERIFY(done && done->completed);
        QCOMPARE(isoDate(done->completedAt), QString("2026-12-24T10:01:00.123Z"));
        QCOMPARE(done->updatedAt, done->completedAt);
        QCOMPARE(done->createdAt, added->createdAt);

        clock = clock.addSecs(60);
        const auto undone = store.setCompleted(added->id, false);
        QVERIFY(undone && !undone->completed && !undone->completedAt.isValid());
        QCOMPARE(isoDate(undone->updatedAt), QString("2026-12-24T10:02:00.123Z"));

        clock = clock.addSecs(60);
        const auto moved = store.setQuadrant(added->id, Quadrant::Schedule);
        QVERIFY(moved && !moved->urgent && moved->important);
        QCOMPARE(isoDate(moved->updatedAt), QString("2026-12-24T10:03:00.123Z"));

        // An edit keeps when the task was made, whatever the caller passes.
        Task edit = *moved;
        edit.title = "Ship it today";
        edit.createdAt = clock.addDays(-400);
        clock = clock.addSecs(60);
        const auto edited = store.update(edit);
        QVERIFY(edited.has_value());
        QCOMPARE(edited->createdAt, added->createdAt);
        QCOMPARE(isoDate(edited->updatedAt), QString("2026-12-24T10:04:00.123Z"));
    }

    void storeRefusesWhatBreaksALimit() {
        TaskStore store(":memory:");
        Task draft;
        QVERIFY(!store.add(draft).has_value()); // no title
        draft.title = "Fine";
        const auto added = store.add(draft);
        QVERIFY(added.has_value());
        QVERIFY(!store.add(*added).has_value()); // the id is taken

        Task edit = *added;
        edit.title = QString(81, 'x');
        QVERIFY(!store.update(edit).has_value());
        QCOMPARE(store.task(added->id)->title, QString("Fine"));
        edit.id = "nope";
        edit.title = "Fine";
        QVERIFY(!store.update(edit).has_value());
        QVERIFY(!store.setCompleted("nope", true).has_value());
        QVERIFY(!store.remove("nope"));
        QVERIFY(!store.restore("nope"));
        QCOMPARE(store.tasks().size(), 1);
    }

    void storeKeepsTasksAcrossARestart() {
        QTemporaryDir dir;
        const QString path = dir.filePath("nested/gsd.sqlite");
        QString kept, trashed;
        {
            TaskStore store(path);
            QVERIFY2(store.isOpen(), qPrintable(store.error()));
            Task draft;
            draft.title = "Keep me";
            draft.description = "https://example.com";
            draft.important = true;
            kept = store.add(draft)->id;
            draft.title = "Bin me";
            trashed = store.add(draft)->id;
            QVERIFY(store.remove(trashed));
            store.setSetting("showCompleted", "0");
        }
        TaskStore store(path);
        QVERIFY2(store.isOpen(), qPrintable(store.error()));
        QCOMPARE(store.tasks().size(), 1);
        QCOMPARE(store.task(kept)->description, QString("https://example.com"));
        QCOMPARE(store.task(kept)->quadrant(), Quadrant::Schedule);
        QCOMPARE(store.trashCount(), 1);
        QCOMPARE(store.setting("showCompleted", "1"), QString("0"));
        QCOMPARE(store.setting("missing", "fallback"), QString("fallback"));

        // Back from the trash exactly as it was.
        QVERIFY(store.restore(trashed));
        QCOMPARE(store.tasks().size(), 2);
        QCOMPARE(store.trashCount(), 0);
        QCOMPARE(store.task(trashed)->title, QString("Bin me"));
    }

    void storeEmptiesTheTrashAfterThirtyDays() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        QDateTime clock = QDateTime::fromString("2026-11-01T12:00:00.000Z", Qt::ISODateWithMs);
        QString id;
        {
            TaskStore store(path, [&] { return clock; });
            Task draft;
            draft.title = "Old";
            id = store.add(draft)->id;
            QVERIFY(store.remove(id));
        }
        {
            // 29 days on, it is still there to restore.
            clock = clock.addDays(29);
            TaskStore store(path, [&] { return clock; });
            QCOMPARE(store.trashCount(), 1);
        }
        clock = clock.addDays(3);
        TaskStore store(path, [&] { return clock; });
        QCOMPARE(store.trashCount(), 0);
        QVERIFY(!store.restore(id));
    }

    void storeRefusesAFileFromANewerVersion() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        {
            TaskStore store(path);
            QVERIFY(store.isOpen());
        }
        {
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "bump");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery(db).exec("PRAGMA user_version = 99");
            db.close();
        }
        QSqlDatabase::removeDatabase("bump");
        QTest::ignoreMessage(QtWarningMsg, "gsd: This data was written by a newer version of GSD");
        TaskStore store(path);
        QVERIFY(!store.isOpen());
        QVERIFY(!store.error().isEmpty());
        Task draft;
        draft.title = "Refused";
        QVERIFY(!store.add(draft).has_value());
    }

    void backupsFromTheOtherClientsRead() {
        const BackupImport web = BackupFile::read(read(QFINDTESTDATA("fixtures/cross-platform/web-backup-2.1.0.json")),
                                                  importTime);
        QCOMPARE(web.problem, BackupImport::Problem::None);
        QCOMPARE(web.version, QString("2.1.0"));
        QCOMPARE(web.backup.tasks.size(), 2);
        QCOMPARE(web.backup.archivedTasks->size(), 1);
        QCOMPARE(web.backup.deletedTasks->size(), 1);
        QCOMPARE(web.skippedRows, 0);
        // Its smart view and which is pinned come along.
        QCOMPARE(web.backup.smartViews->size(), 1);
        QCOMPARE(web.backup.smartViews->first().name, QString("Overdue work"));
        QCOMPARE(web.backup.smartViews->first().rest.value("description").toString(),
                 QString("Everything late and tagged work"));
        QCOMPARE(*web.backup.pinnedViews, QStringList{"custom-view-1"});
        QVERIFY(web.backup.archivedTasks->first().archivedAt != importTime);

        const BackupImport ios = BackupFile::read(read(QFINDTESTDATA("fixtures/cross-platform/ios-backup-export.json")),
                                                  importTime);
        QCOMPARE(ios.problem, BackupImport::Problem::None);
        QCOMPARE(ios.backup.tasks.size(), 2);
        QCOMPARE(ios.skippedRows, 0);

        const BackupImport picks = BackupFile::read(
            read(QFINDTESTDATA("fixtures/cross-platform/web-top-three-2.2.0.json")), importTime);
        QCOMPARE(picks.version, QString("2.2.0"));
        QCOMPARE(picks.backup.tasks.size(), 3);
        QCOMPARE(picks.skippedRows, 0);

        const BackupImport saved = BackupFile::read(
            read(QFINDTESTDATA("fixtures/cross-platform/web-saved-14.2.0.json")), importTime);
        QCOMPARE(saved.problem, BackupImport::Problem::None);
        QCOMPARE(saved.version, QString("2.1.0"));
        QCOMPARE(saved.backup.tasks.size(), 1);
        QVERIFY(saved.backup.tasks.first().savedAt.isValid());
        QCOMPARE(saved.skippedRows, 0);
    }

    void dueTimesFollowTheSharedCorpus() {
        const QJsonArray cases = QJsonDocument::fromJson(read(QFINDTESTDATA("fixtures/cross-platform/due-time-corpus.json")))
                                     .object().value("cases").toArray();
        int ran = 0;
        for (const QJsonValue &value : cases) {
            const QJsonObject c = value.toObject();
            const QByteArray name = c.value("name").toString().toUtf8();
            const QString op = c.value("op").toString();
            const QTimeZone zone(c.value("zone").toString().toLatin1());
            QVERIFY2(zone.isValid(), name);
            const QJsonObject expect = c.value("expect").toObject();
            const QDateTime due = parseIsoDate(c.value("due").toString());
            if (op == "classify") {
                const auto time = DueTime::timeOf(due, zone);
                QVERIFY2(expect.value("allDay").toBool() == !time.has_value(), name);
                QVERIFY2(DueTime::dateOf(due, zone).toString(Qt::ISODate) == expect.value("localDate").toString(), name);
                QVERIFY2((time ? time->toString("HH:mm") : QString()) == expect.value("displayTime").toString(), name);
            } else if (op == "onDate") {
                const QDate date = QDate::fromString(c.value("date").toString(), Qt::ISODate);
                QVERIFY2(date.isValid(), name);
                const QString moved = isoDate(DueTime::onDate(due, date, zone));
                QVERIFY2(moved == expect.value("due").toString(), name + " gave " + moved.toUtf8());
            } else if (op == "atTime") {
                std::optional<QTime> time;
                if (!c.value("time").isNull())
                    time = QTime::fromString(c.value("time").toString(), "HH:mm");
                QVERIFY2(!time || time->isValid(), name);
                const QString set = isoDate(DueTime::atTime(due, time, zone));
                QVERIFY2(set == expect.value("due").toString(), name + " gave " + set.toUtf8());
            } else {
                // Reminders are the rest of the corpus. A new kind of case
                // fails here until it is run.
                QVERIFY2(op == "timedReminderFire" || op == "allDayReminderFire", name);
                // Each kind says which sort of due date it is about.
                QVERIFY2(DueTime::timeOf(due, zone).has_value() == (op == "timedReminderFire"), name);
                Task task = taskOf("remind-1", "Remind me");
                task.dueDate = due;
                if (!c.value("notifyBefore").isNull())
                    task.notifyBefore = c.value("notifyBefore").toInt();
                if (!c.value("snoozedUntil").isNull() && !c.value("snoozedUntil").isUndefined())
                    task.snoozedUntil = parseIsoDate(c.value("snoozedUntil").toString());
                ReminderSettings settings;
                settings.defaultReminder = c.value("defaultReminder").toInt();
                settings.setQuietHours(c.value("quietHoursStart").toString(), c.value("quietHoursEnd").toString());
                const auto fire = ReminderPlanner::fireTime(task, settings, parseIsoDate(c.value("now").toString()), zone);
                const QString got = fire ? isoDate(*fire) : QString();
                QVERIFY2(got == expect.value("fire").toString(), name + " gave " + got.toUtf8());
            }
            ++ran;
        }
        QCOMPARE(ran, 118);
    }

    void remindersAreForTasksThatStillWantOne() {
        const QTimeZone zone("America/Chicago");
        const QDateTime now = parseIsoDate("2026-09-24T12:00:00.000Z");
        ReminderSettings settings;
        Task task = taskOf("remind-1", "Remind me");
        task.dueDate = parseIsoDate("2026-09-24T20:30:00.000Z");
        task.notifyBefore = 30;
        const QDateTime planned = parseIsoDate("2026-09-24T20:00:00.000Z");
        QCOMPARE(ReminderPlanner::fireTime(task, settings, now, zone), std::optional<QDateTime>(planned));

        // No due date, finished, saved for later, switched off for the task
        // or for the device: none of these is reminded of.
        for (const auto &change : std::initializer_list<std::function<void(Task &, ReminderSettings &)>>{
                 [](Task &t, ReminderSettings &) { t.dueDate = {}; },
                 [](Task &t, ReminderSettings &) { t.completed = true; },
                 [&](Task &t, ReminderSettings &) { t.savedAt = now; },
                 [](Task &t, ReminderSettings &) { t.notificationEnabled = false; },
                 [](Task &, ReminderSettings &s) { s.enabled = false; }}) {
            Task changed = task;
            ReminderSettings changedSettings = settings;
            change(changed, changedSettings);
            QVERIFY(!ReminderPlanner::fireTime(changed, changedSettings, now, zone).has_value());
        }

        // Once reminded, that is it, unless a snooze asks again: one that
        // outlasts the reminder's own time is then the time.
        task.notificationSent = true;
        QVERIFY(!ReminderPlanner::fireTime(task, settings, now, zone).has_value());
        const QDateTime later = parseIsoDate("2026-09-24T20:10:00.000Z");
        task.snoozedUntil = later.addSecs(3600);
        QCOMPARE(ReminderPlanner::fireTime(task, settings, later, zone), std::optional<QDateTime>(task.snoozedUntil));
        // A snooze that has run out asks for nothing.
        QVERIFY(!ReminderPlanner::fireTime(task, settings, task.snoozedUntil, zone).has_value());

        // Quiet hours put off a timed reminder too, over midnight as well.
        Task night = taskOf("remind-2", "Night");
        night.dueDate = parseIsoDate("2026-09-25T04:30:00.000Z"); // 23:30 in Chicago
        night.notifyBefore = 0;
        settings.setQuietHours("22:00", "07:00");
        QCOMPARE(ReminderPlanner::fireTime(night, settings, now, zone),
                 std::optional<QDateTime>(parseIsoDate("2026-09-25T12:00:00.000Z")));
        // Quiet hours that do not read are off.
        settings.setQuietHours("22:00", "late");
        QVERIFY(!settings.quietStart.isValid());
        QCOMPARE(ReminderPlanner::fireTime(night, settings, now, zone), std::optional<QDateTime>(night.dueDate));
    }

    void reminderOffsetsAreSaidAndOfferedAsElsewhere() {
        auto label = [](int minutes) {
            const ReminderLabel shape = ReminderLabel::of(minutes);
            return QString("%1:%2").arg(shape.unit).arg(shape.count);
        };
        QCOMPARE(label(0), QString("%1:0").arg(ReminderLabel::AtTime));
        QCOMPARE(label(1), QString("%1:1").arg(ReminderLabel::Minutes));
        QCOMPARE(label(45), QString("%1:45").arg(ReminderLabel::Minutes));
        QCOMPARE(label(60), QString("%1:1").arg(ReminderLabel::Hours));
        QCOMPARE(label(90), QString("%1:90").arg(ReminderLabel::Minutes));
        QCOMPARE(label(120), QString("%1:2").arg(ReminderLabel::Hours));
        QCOMPARE(label(1440), QString("%1:1").arg(ReminderLabel::Days));
        QCOMPARE(label(2160), QString("%1:36").arg(ReminderLabel::Hours));
        QCOMPARE(label(2880), QString("%1:2").arg(ReminderLabel::Days));

        const QList<int> presets{0, 5, 15, 30, 60, 120, 1440};
        QCOMPARE(ReminderOptions::including(std::nullopt), presets);
        QCOMPARE(ReminderOptions::including(30), presets);
        // An offset from another app is offered as itself, in its place.
        QCOMPARE(ReminderOptions::including(45), (QList<int>{0, 5, 15, 30, 45, 60, 120, 1440}));
        QCOMPARE(Snooze::presets(), (QList<int>{15, 30, 60, 180, 1440, 10080}));
    }

    void duePresetsResolveOnTheLocalWeek() {
        const QDate wednesday(2026, 12, 23);
        QCOMPARE(DuePreset::today(wednesday), wednesday);
        QCOMPARE(DuePreset::thisWeek(wednesday), QDate(2026, 12, 25));
        QCOMPARE(DuePreset::thisWeek(QDate(2026, 12, 21)), QDate(2026, 12, 25));
        QCOMPARE(DuePreset::thisWeek(QDate(2026, 12, 25)), QDate(2026, 12, 25));
        // A weekend looks to the Friday after.
        QCOMPARE(DuePreset::thisWeek(QDate(2026, 12, 26)), QDate(2027, 1, 1));
        QCOMPARE(DuePreset::thisWeek(QDate(2026, 12, 27)), QDate(2027, 1, 1));
        // Next week is the Monday strictly after today.
        QCOMPARE(DuePreset::nextWeek(wednesday), QDate(2026, 12, 28));
        QCOMPARE(DuePreset::nextWeek(QDate(2026, 12, 21)), QDate(2026, 12, 28));
        QCOMPARE(DuePreset::nextWeek(QDate(2026, 12, 27)), QDate(2026, 12, 28));
        QCOMPARE(DuePreset::nextWeek(QDate(2026, 12, 26)), QDate(2026, 12, 28));
    }

    void repeatsCountOnTheLocalCalendar() {
        const QTimeZone chicago("America/Chicago");
        auto next = [&](const QString &due, const QString &recurrence) {
            return isoDate(Recurrence::nextDueDate(parseIsoDate(due), recurrence, chicago));
        };
        QCOMPARE(next("2026-09-24T05:00:00.000Z", "daily"), QString("2026-09-25T05:00:00.000Z"));
        QCOMPARE(next("2026-09-24T20:30:00.000Z", "weekly"), QString("2026-10-01T20:30:00.000Z"));
        QCOMPARE(next("2026-09-24T05:00:00.000Z", "monthly"), QString("2026-10-24T05:00:00.000Z"));
        // The end of a long month lands on the end of a short one.
        QCOMPARE(next("2027-01-31T06:00:00.000Z", "monthly"), QString("2027-02-28T06:00:00.000Z"));
        QCOMPARE(next("2028-01-31T06:00:00.000Z", "monthly"), QString("2028-02-29T06:00:00.000Z"));
        // Local midnight stays local midnight when the clocks go back, and
        // when they go forward.
        QCOMPARE(next("2026-11-01T05:00:00.000Z", "daily"), QString("2026-11-02T06:00:00.000Z"));
        QCOMPARE(next("2026-10-28T05:00:00.000Z", "weekly"), QString("2026-11-04T06:00:00.000Z"));
        QCOMPARE(next("2027-03-13T06:00:00.000Z", "daily"), QString("2027-03-14T06:00:00.000Z"));
        QCOMPARE(next("2027-03-14T06:00:00.000Z", "daily"), QString("2027-03-15T05:00:00.000Z"));
        QVERIFY(!Recurrence::nextDueDate(parseIsoDate("2026-09-24T05:00:00.000Z"), "none", chicago).isValid());
        QVERIFY(!Recurrence::nextDueDate({}, "daily", chicago).isValid());
    }

    void completingARepeatingTaskAddsTheNext() {
        QDateTime clock = QDateTime::fromString("2026-12-24T10:00:00.000Z", Qt::ISODateWithMs);
        TaskStore store(":memory:", [&] { return clock = clock.addSecs(60); });
        store.setTimeZone(QTimeZone("America/Chicago"));
        QCOMPARE(store.today(), QDate(2026, 12, 24));

        Task draft;
        draft.title = "Water the plants";
        draft.important = true;
        draft.recurrence = "weekly";
        draft.dueDate = parseIsoDate("2026-12-24T06:00:00.000Z");
        draft.tags = {"home"};
        draft.subtasks = {{"s1", "Fill the can", true}, {"s2", "Balcony too", false}};
        draft.notificationSent = true;
        draft.snoozedUntil = parseIsoDate("2026-12-24T09:00:00.000Z");
        draft.focusDate = "2026-12-24";
        draft.focusRank = 1;
        draft.timeEntries = {{"t1", parseIsoDate("2026-12-23T10:00:00.000Z"), parseIsoDate("2026-12-23T10:05:00.000Z"), {}}};
        const Task first = *store.add(draft);

        std::optional<Task> next;
        const Task done = *store.setCompleted(first.id, true, &next);
        QVERIFY(done.completed);
        QVERIFY(next.has_value());
        QCOMPARE(store.tasks().size(), 2);
        // A new task, due a week on, with everything to do again.
        QVERIFY(next->id != first.id);
        QCOMPARE(next->title, QString("Water the plants"));
        QCOMPARE(next->recurrence, QString("weekly"));
        QCOMPARE(isoDate(next->dueDate), QString("2026-12-31T06:00:00.000Z"));
        QVERIFY(!next->completed && !next->completedAt.isValid());
        QCOMPARE(next->createdAt, done.completedAt);
        QCOMPARE(next->updatedAt, done.completedAt);
        QCOMPARE(next->parentTaskId, std::optional<QString>(first.id));
        QCOMPARE(next->subtasks.size(), 2);
        QVERIFY(!next->subtasks[0].completed && !next->subtasks[1].completed);
        QVERIFY(next->timeEntries.isEmpty());
        QVERIFY(!next->notificationSent && !next->snoozedUntil.isValid());
        QVERIFY(!next->focusDate && !next->focusRank);
        // The one that was completed keeps what it had, as history.
        QVERIFY(done.subtasks[0].completed);
        QCOMPARE(done.timeEntries.size(), 1);

        // Asked again for the state it has, nothing is written and nothing follows.
        const QDateTime stamped = store.task(first.id)->updatedAt;
        store.setCompleted(first.id, true, &next);
        QVERIFY(!next.has_value());
        QCOMPARE(store.tasks().size(), 2);
        QCOMPARE(store.task(first.id)->updatedAt, stamped);
        // Bringing it back makes no task either, and removes none.
        store.setCompleted(first.id, false, &next);
        QVERIFY(!next.has_value());
        QCOMPARE(store.tasks().size(), 2);

        // The lineage stays one level deep: every instance names the first.
        const QString second = store.tasks().last().id;
        store.setCompleted(second, true, &next);
        QVERIFY(next.has_value());
        QCOMPARE(next->parentTaskId, std::optional<QString>(first.id));
        QCOMPARE(isoDate(next->dueDate), QString("2027-01-07T06:00:00.000Z"));

        // With no due date the next one has none, and a task that does not
        // repeat is only completed.
        Task undated;
        undated.title = "Stretch";
        undated.recurrence = "daily";
        const Task stretch = *store.add(undated);
        store.setCompleted(stretch.id, true, &next);
        QVERIFY(next.has_value() && !next->dueDate.isValid());
        Task once;
        once.title = "Renew the passport";
        const Task passport = *store.add(once);
        const qsizetype had = store.tasks().size();
        store.setCompleted(passport.id, true, &next);
        QVERIFY(!next.has_value());
        QCOMPARE(store.tasks().size(), had);
    }

    void anExportReadsBackTheSame() {
        // What the other clients wrote goes out again with every task intact.
        for (const QString name : {"web-backup-2.1.0.json", "ios-backup-export.json", "web-top-three-2.2.0.json",
                                   "web-saved-14.2.0.json"}) {
            const BackupImport first = BackupFile::read(read(QFINDTESTDATA("fixtures/cross-platform/" + name)),
                                                        importTime);
            const QByteArray written = BackupFile::write(first.backup, importTime);
            const BackupImport second = BackupFile::read(written, importTime.addDays(1));
            QCOMPARE(second.problem, BackupImport::Problem::None);
            QCOMPARE(second.skippedRows, 0);
            QCOMPARE(second.backup.tasks.size(), first.backup.tasks.size());
            for (qsizetype i = 0; i < first.backup.tasks.size(); ++i)
                QCOMPARE(second.backup.tasks[i].toJson(), first.backup.tasks[i].toJson());
            if (first.backup.archivedTasks.has_value() && !first.backup.archivedTasks->isEmpty()) {
                QCOMPARE(second.backup.archivedTasks->size(), first.backup.archivedTasks->size());
                QCOMPARE(second.backup.archivedTasks->first().archivedAt,
                         first.backup.archivedTasks->first().archivedAt);
            }
            if (first.backup.deletedTasks.has_value() && !first.backup.deletedTasks->isEmpty()) {
                QCOMPARE(second.backup.deletedTasks->size(), first.backup.deletedTasks->size());
                QCOMPARE(second.backup.deletedTasks->first().deletedAt, first.backup.deletedTasks->first().deletedAt);
                QCOMPARE(second.backup.deletedTasks->first().task.toJson(),
                         first.backup.deletedTasks->first().task.toJson());
            }
        }
    }

    void anExportHasTheSharedShape() {
        Backup backup;
        backup.tasks << taskOf("task-1", "One");
        backup.deletedTasks.emplace();
        const QByteArray written = BackupFile::write(backup, importTime);
        const QJsonObject root = QJsonDocument::fromJson(written).object();
        QCOMPARE(root.value("version"), QJsonValue("2.2.0"));
        QCOMPARE(root.value("exportedAt").toString(), QString("2026-12-24T12:00:00.000Z"));
        QCOMPARE(root.value("tasks").toArray().first().toObject().value("quadrant").toString(),
                 QString("not-urgent-not-important"));
        // A list that is not held is not written: it says nothing, where an
        // empty one would tell a Replace elsewhere to clear that store.
        QVERIFY(!root.contains("archivedTasks"));
        QVERIFY(root.value("deletedTasks").isArray());
        QVERIFY(!root.contains("smartViews"));
        // Two spaces a level, keys in order, one line break at the end.
        const QList<QByteArray> lines = written.split('\n');
        QCOMPARE(lines.at(0), QByteArray("{"));
        QVERIFY(lines.at(1).startsWith("  \"deletedTasks\""));
        QVERIFY(written.contains("\n      \"id\": \"task-1\""));
        QVERIFY(written.endsWith("}\n") && !written.endsWith("\n\n"));
    }

    void aFileThatIsNotABackupIsRefused() {
        QCOMPARE(BackupFile::read("not json at all", importTime).problem, BackupImport::Problem::NotABackup);
        QCOMPARE(BackupFile::read("[1, 2]", importTime).problem, BackupImport::Problem::NotABackup);
        // No list of tasks must never read as an empty one.
        QCOMPARE(backupOf({{"version", "2.2.0"}, {"archivedTasks", QJsonArray()}}).problem,
                 BackupImport::Problem::NotABackup);
        QCOMPARE(backupOf({{"tasks", QJsonArray()}}).problem, BackupImport::Problem::None);

        QCOMPARE(BackupFile::read(QByteArray(BackupFile::maxBytes + 1, ' '), importTime).problem,
                 BackupImport::Problem::TooLarge);
        // The three lists are counted together.
        QJsonArray many, more;
        for (int i = 0; i < 6000; ++i)
            many << row(QString("task-%1").arg(i), "T");
        for (int i = 0; i < 4001; ++i)
            more << row(QString("gone-%1").arg(i), "T");
        QCOMPARE(backupOf({{"tasks", many}, {"deletedTasks", more}}).problem, BackupImport::Problem::TooLarge);
        more.removeLast();
        QCOMPARE(backupOf({{"tasks", many}, {"deletedTasks", more}}).problem, BackupImport::Problem::None);
    }

    void oneBadRowNeverCostsTheRest() {
        const BackupImport file = backupOf(
            {{"version", 3},
             {"tasks", QJsonArray{row("good-1", "Good"),
                                  row("long-1", QString(81, 'x')),                       // over the title limit
                                  QJsonObject{{"id", "bare-1"}, {"title", "No flags"}},   // not a task
                                  QJsonObject{{"title", "No id"}},                        // names no task
                                  "just a string",
                                  row("good-1", "Twice"),                                 // the first one stands
                                  row("pick-1", "Picked", {{"focusDate", "2026-11-07"}, {"focusRank", 2}}),
                                  row("pick-2", "Bad pick", {{"focusDate", "2026-13-45"}, {"focusRank", 2}}),
                                  row("pick-3", "Bad rank", {{"focusDate", "2026-11-07"}, {"focusRank", "one"}})}},
             {"archivedTasks", QJsonArray{row("arch-1", "Archived", {{"archivedAt", "not a date"}}), 7}}});
        QCOMPARE(file.problem, BackupImport::Problem::None);
        QCOMPARE(file.version, QString("3"));
        QCOMPARE(titlesOf(file.backup.tasks), QStringList({"Bad pick", "Bad rank", "Good", "Picked"}));
        QCOMPARE(file.skippedRows, 6);
        QCOMPARE(file.skippedIds, QSet<QString>({"long-1", "bare-1"}));
        for (const Task &task : file.backup.tasks) {
            QCOMPARE(task.focusDate.has_value(), task.title == "Picked");
            QCOMPARE(task.focusRank.has_value(), task.title == "Picked");
        }
        // A date that goes with a row and does not read becomes now.
        QCOMPARE(file.backup.archivedTasks->size(), 1);
        QCOMPARE(file.backup.archivedTasks->first().archivedAt, importTime);
        QVERIFY(!file.backup.deletedTasks.has_value());
        QCOMPARE(backupOf({{"tasks", QJsonArray()}}).version, QString("1"));
    }

    void mergeAddsBesideWhatIsHere() {
        StoreContents here;
        here.tasks << taskOf("same-1", "Mine");
        here.archive << ArchivedTask{taskOf("arch-1", "My archived"), importTime.addDays(-5)};
        here.trash << DeletedTask{taskOf("gone-1", "My trashed"), importTime.addDays(-2)};

        const BackupImport file = backupOf(
            {{"tasks", QJsonArray{row("child-1", "Child", {{"dependencies", QJsonArray{"same-1"}}, {"parentTaskId", "same-1"}}),
                                  row("same-1", "Theirs"), row("gone-1", "Their copy of my trashed")}},
             {"archivedTasks", QJsonArray{row("arch-1", "Their archived"), row("arch-2", "New archived"),
                                          row("child-1", "A task's id")}},
             {"deletedTasks", QJsonArray{row("gone-2", "New trashed"), row("arch-2", "Already archived")}}});
        const ImportPlan plan = ImportPlanner::merge(here, file, importTime);
        QVERIFY(!plan.refused);
        QCOMPARE(plan.imported, 3);
        QCOMPARE(plan.removed, 0);
        QCOMPARE(titlesOf(plan.contents.tasks),
                 QStringList({"Child", "Mine", "Their copy of my trashed", "Theirs"}));

        // The taken ids got new ones, and what pointed at them follows, even
        // though the child comes first in the file.
        QHash<QString, Task> byTitle;
        for (const Task &task : plan.contents.tasks)
            byTitle.insert(task.title, task);
        const QString renamed = byTitle["Theirs"].id;
        QVERIFY(renamed != "same-1" && renamed.size() == 21);
        QCOMPARE(byTitle["Mine"].id, QString("same-1"));
        QCOMPARE(byTitle["Child"].dependencies, QStringList{renamed});
        QCOMPARE(*byTitle["Child"].parentTaskId, renamed);
        QVERIFY(byTitle["Their copy of my trashed"].id != "gone-1");
        QCOMPARE(byTitle["Theirs"].updatedAt, importTime);
        QVERIFY(byTitle["Mine"].updatedAt != importTime);

        // In the archive and the trash, what is here wins, and no id repeats.
        QCOMPARE(plan.contents.archive.size(), 2);
        QCOMPARE(plan.contents.archive[0].task.title, QString("My archived"));
        QCOMPARE(plan.contents.archive[1].task.title, QString("New archived"));
        QCOMPARE(plan.contents.trash.size(), 2);
        QCOMPARE(plan.contents.trash[1].task.title, QString("New trashed"));
    }

    void replaceMakesTheStoreWhatTheFileSays() {
        StoreContents here;
        here.tasks << taskOf("keep-1", "Stays, rewritten") << taskOf("drop-1", "Goes") << taskOf("long-1", "Kept as it is");
        here.archive << ArchivedTask{taskOf("arch-1", "My archived"), importTime.addDays(-5)};
        here.trash << DeletedTask{taskOf("gone-1", "My trashed"), importTime.addDays(-2)}
                   << DeletedTask{taskOf("back-1", "Trashed here, live in the file"), importTime.addDays(-2)};

        const BackupImport file = backupOf(
            {{"tasks", QJsonArray{row("keep-1", "Theirs"), row("new-1", "New"), row("long-1", QString(81, 'x')),
                                  row("back-1", "Back again")}},
             {"deletedTasks", QJsonArray{row("gone-9", "Their trashed"), row("new-1", "A task's id")}}});
        const ImportPlan plan = ImportPlanner::replace(here, file, importTime);
        QVERIFY(!plan.refused);
        QCOMPARE(plan.imported, 3);
        QCOMPARE(plan.removed, 1); // only "Goes": the file never names it
        QCOMPARE(titlesOf(plan.contents.tasks), QStringList({"Back again", "Kept as it is", "New", "Theirs"}));
        // The file says nothing about the archive, so it is left alone.
        QCOMPARE(plan.contents.archive.size(), 1);
        // It does list a trash, which replaces the one here.
        QCOMPARE(plan.contents.trash.size(), 1);
        QCOMPARE(plan.contents.trash.first().task.title, QString("Their trashed"));

        // An empty list that is there clears the store.
        const ImportPlan cleared = ImportPlanner::replace(
            here, backupOf({{"tasks", QJsonArray()}, {"archivedTasks", QJsonArray()}}), importTime);
        QVERIFY(!cleared.refused);
        QCOMPARE(cleared.removed, 3);
        QVERIFY(cleared.contents.tasks.isEmpty() && cleared.contents.archive.isEmpty());
        QCOMPARE(cleared.contents.trash.size(), 2);
    }

    void replaceRefusesAFileItCanRestoreNothingFrom() {
        StoreContents here;
        here.tasks << taskOf("mine-1", "Mine");
        // Another app's export: rows, and none of them a task.
        const BackupImport other = backupOf(
            {{"tasks", QJsonArray{QJsonObject{{"id", "x1"}, {"name", "Not ours"}}, QJsonObject{{"text", "Nor this"}}}}});
        QCOMPARE(other.problem, BackupImport::Problem::None);
        const ImportPlan plan = ImportPlanner::replace(here, other, importTime);
        QVERIFY(plan.refused);
        QCOMPARE(plan.contents.tasks.size(), 1);
        // Merge deletes nothing, so it just reports the rows it left out.
        const ImportPlan merged = ImportPlanner::merge(here, other, importTime);
        QVERIFY(!merged.refused);
        QCOMPARE(merged.imported, 0);
        QCOMPARE(merged.contents.tasks.size(), 1);
    }

    void storeImportsWholeOrNotAtAll() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        const BackupImport web = BackupFile::read(read(QFINDTESTDATA("fixtures/cross-platform/web-backup-2.1.0.json")),
                                                  importTime);
        {
            TaskStore store(path, [] { return importTime; });
            Task mine;
            mine.title = "Mine";
            QVERIFY(store.add(mine).has_value());
            int changes = 0;
            connect(&store, &TaskStore::changed, this, [&] { ++changes; });

            bool applied = false;
            const ImportPlan merged = store.importBackup(web, false, &applied);
            QVERIFY(applied);
            QCOMPARE(merged.imported, 2);
            QCOMPARE(changes, 1);
            QCOMPARE(store.tasks().size(), 3);
            QCOMPARE(store.contents().archive.size(), 1);
            QCOMPARE(store.trashCount(), 1);
            QCOMPARE(store.task("web-task-1")->updatedAt, importTime);

            // A refused Replace writes nothing.
            const ImportPlan refused = store.importBackup(
                backupOf({{"tasks", QJsonArray{QJsonObject{{"id", "x1"}}}}}), true, &applied);
            QVERIFY(refused.refused && !applied);
            QCOMPARE(store.tasks().size(), 3);
        }
        TaskStore store(path, [] { return importTime; });
        QCOMPARE(store.tasks().size(), 3);
        QCOMPARE(store.contents().archive.size(), 1);
        // The file's trashed task was deleted months before: opening the
        // store again empties what is past its 30 days, imported or not.
        QCOMPARE(store.trashCount(), 0);

        // What it holds goes out again: the archive too, now that there is one.
        const Backup out = store.backup();
        QCOMPARE(out.tasks.size(), 3);
        QCOMPARE(out.archivedTasks->size(), 1);
        QVERIFY(out.deletedTasks->isEmpty());

        bool applied = false;
        const ImportPlan replaced = store.importBackup(web, true, &applied);
        QVERIFY(applied);
        QCOMPARE(replaced.removed, 1);
        QCOMPARE(titlesOf(store.tasks()), QStringList({"Blocked on the first one", "Ship the parity fixes"}));
    }

    void storeFromTheFirstVersionGainsAnArchive() {
        QTemporaryDir dir;
        const QString path = dir.filePath("gsd.sqlite");
        {
            QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "v1");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery query(db);
            QVERIFY(query.exec("CREATE TABLE tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL)"));
            QVERIFY(query.exec("CREATE TABLE deleted_tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL, "
                               "deleted_at INTEGER NOT NULL)"));
            QVERIFY(query.exec("CREATE TABLE settings (key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL)"));
            query.prepare("INSERT INTO tasks (id, body) VALUES (?, ?)");
            query.addBindValue("old-1");
            query.addBindValue(QString::fromUtf8(QJsonDocument(row("old-1", "From before")).toJson()));
            QVERIFY(query.exec());
            QVERIFY(query.exec("PRAGMA user_version = 1"));
            db.close();
        }
        QSqlDatabase::removeDatabase("v1");
        TaskStore store(path);
        QVERIFY2(store.isOpen(), qPrintable(store.error()));
        QCOMPARE(store.task("old-1")->title, QString("From before"));
        bool applied = false;
        store.importBackup(backupOf({{"tasks", QJsonArray()}, {"archivedTasks", QJsonArray{row("arch-1", "A")}}}),
                           false, &applied);
        QVERIFY(applied);
        QCOMPARE(store.contents().archive.size(), 1);
    }

    void escalationMatchesTheSharedCorpus() {
        const QJsonObject doc = QJsonDocument::fromJson(
                                    read(QFINDTESTDATA("fixtures/cross-platform/escalation-corpus.json")))
                                    .object();
        QCOMPARE(doc.value("version").toInt(), 1);
        const QJsonArray cases = doc.value("cases").toArray();
        QCOMPARE(cases.size(), 38);
        for (const QJsonValue &val : cases) {
            const QJsonObject c = val.toObject();
            const QString name = c.value("name").toString();
            const QTimeZone zone(c.value("zone").toString().toUtf8());
            QVERIFY2(zone.isValid(), qPrintable(name + ": zone"));
            const QDateTime now = parseIsoDate(c.value("now").toString());
            QVERIFY2(now.isValid(), qPrintable(name + ": now"));
            std::optional<int> windowDays;
            if (!c.value("windowDays").isNull() && !c.value("windowDays").isUndefined())
                windowDays = c.value("windowDays").toInt();

            const QJsonObject t = c.value("task").toObject();
            Task task;
            task.id = QStringLiteral("t");
            task.title = QStringLiteral("t");
            task.urgent = t.value("urgent").toBool(false);
            task.important = t.value("important").toBool(false);
            task.completed = t.value("completed").toBool(false);
            task.createdAt = QDateTime::fromMSecsSinceEpoch(0, QTimeZone::UTC);
            task.updatedAt = task.createdAt;
            if (t.value("dueDate").isString())
                task.dueDate = parseIsoDate(t.value("dueDate").toString());
            if (t.value("savedAt").isString())
                task.savedAt = parseIsoDate(t.value("savedAt").toString());
            if (t.value("snoozedUntil").isString())
                task.snoozedUntil = parseIsoDate(t.value("snoozedUntil").toString());
            if (t.value("recurrence").isString())
                task.recurrence = t.value("recurrence").toString();

            const Escalation::Result r = Escalation::evaluate(task, now, windowDays, zone);
            const QJsonObject exp = c.value("expect").toObject();
            QVERIFY2(r.escalating == exp.value("escalating").toBool(), qPrintable(name + ": escalating"));
            if (exp.value("daysUntilDue").isNull()) {
                QVERIFY2(!r.daysUntilDue.has_value(), qPrintable(name + ": daysUntilDue null"));
            } else {
                QVERIFY2(r.daysUntilDue.has_value(), qPrintable(name + ": daysUntilDue value"));
                QVERIFY2(*r.daysUntilDue == exp.value("daysUntilDue").toInt(), qPrintable(name + ": daysUntilDue"));
            }
            const QString reason = r.reason ? Escalation::reasonId(*r.reason) : QString();
            const QString expReason = exp.value("reason").isString() ? exp.value("reason").toString() : QString();
            QVERIFY2(reason == expReason, qPrintable(name + ": reason"));
            const QString target = r.target ? Escalation::targetId(*r.target) : QString();
            const QString expTarget = exp.value("target").isString() ? exp.value("target").toString() : QString();
            QVERIFY2(target == expTarget, qPrintable(name + ": target"));
        }
    }

    void topThreeMatchesTheSharedCorpus() {
        const QJsonObject doc = QJsonDocument::fromJson(
                                    read(QFINDTESTDATA("fixtures/cross-platform/top-three-corpus.json")))
                                    .object();
        QCOMPARE(doc.value("version").toInt(), 1);
        const QJsonArray cases = doc.value("cases").toArray();
        QCOMPARE(cases.size(), 123);

        const auto activeTasks = [](const QJsonObject &c) {
            QList<Task> out;
            const QDateTime defaultStamp = parseIsoDate(QStringLiteral("2026-10-01T00:00:00.000Z"));
            for (const QJsonValue &val : c.value("tasks").toArray()) {
                const QJsonObject t = val.toObject();
                const QString loc = t.value("location").isString() ? t.value("location").toString()
                                                                   : QStringLiteral("active");
                if (loc != QLatin1String("active"))
                    continue;
                Task task;
                task.id = t.value("id").toString();
                task.title = task.id;
                task.urgent = t.value("urgent").toBool(false);
                task.important = t.value("important").toBool(false);
                task.completed = t.value("completed").toBool(false);
                task.createdAt = t.value("createdAt").isString() ? parseIsoDate(t.value("createdAt").toString())
                                                                 : defaultStamp;
                task.updatedAt = t.value("updatedAt").isString() ? parseIsoDate(t.value("updatedAt").toString())
                                                                 : defaultStamp;
                if (t.value("dueDate").isString())
                    task.dueDate = parseIsoDate(t.value("dueDate").toString());
                if (t.value("savedAt").isString())
                    task.savedAt = parseIsoDate(t.value("savedAt").toString());
                if (t.value("focusDate").isString())
                    task.focusDate = t.value("focusDate").toString();
                if (t.value("focusRank").isDouble()) {
                    const double raw = t.value("focusRank").toDouble();
                    task.focusRank = std::floor(raw) == raw ? static_cast<int>(raw) : 0;
                }
                out << task;
            }
            return out;
        };

        const auto parseSyncRow = [](const QJsonObject &r) {
            TopThree::SyncRow row;
            row.updatedAtMs = parseIsoDate(r.value("updatedAt").toString()).toMSecsSinceEpoch();
            if (r.value("focusDate").isString())
                row.focusDate = r.value("focusDate").toString();
            if (r.value("focusRank").isDouble())
                row.focusRank = r.value("focusRank").toInt();
            if (r.value("savedAt").isString())
                row.savedAtMs = parseIsoDate(r.value("savedAt").toString()).toMSecsSinceEpoch();
            return row;
        };

        const auto toStrings = [](const QJsonArray &arr) {
            QStringList out;
            for (const QJsonValue &v : arr)
                out << v.toString();
            return out;
        };

        for (const QJsonValue &val : cases) {
            const QJsonObject c = val.toObject();
            const QString name = c.value("name").toString();
            const QString op = c.value("op").toString();
            const QTimeZone zone = c.value("zone").isString() ? QTimeZone(c.value("zone").toString().toUtf8())
                                                              : QTimeZone::UTC;
            QVERIFY2(zone.isValid(), qPrintable(name + ": zone"));
            const QDateTime now = c.value("now").isString() ? parseIsoDate(c.value("now").toString())
                                                            : QDateTime::fromMSecsSinceEpoch(0, QTimeZone::UTC);
            std::optional<int> windowDays;
            if (c.value("windowDays").isDouble())
                windowDays = c.value("windowDays").toInt();
            const QJsonObject exp = c.value("expect").toObject();

            if (op == QLatin1String("picks")) {
                const TopThree::Picks r = TopThree::todaysPicks(activeTasks(c), now, zone);
                QVERIFY2(r.picks == toStrings(exp.value("picks").toArray()), qPrintable(name + ": picks"));
                QVERIFY2(r.overflow == toStrings(exp.value("overflow").toArray()), qPrintable(name + ": overflow"));
                QVERIFY2(r.needsTidy == exp.value("needsTidy").toBool(), qPrintable(name + ": needsTidy"));
            } else if (op == QLatin1String("nextRank")) {
                const auto r = TopThree::nextRank(activeTasks(c), now, zone);
                if (exp.value("rank").isNull())
                    QVERIFY2(!r.has_value(), qPrintable(name + ": rank null"));
                else
                    QVERIFY2(r == exp.value("rank").toInt(), qPrintable(name + ": rank"));
            } else if (op == QLatin1String("tidy")) {
                const QList<TopThree::Write> writes = TopThree::tidy(activeTasks(c), now, zone);
                const QJsonArray expWrites = exp.value("writes").toArray();
                QVERIFY2(writes.size() == expWrites.size(), qPrintable(name + ": writes size"));
                for (int i = 0; i < writes.size(); ++i) {
                    const QJsonObject ew = expWrites[i].toObject();
                    QVERIFY2(writes[i].id == ew.value("id").toString(), qPrintable(name + ": write id"));
                    const std::optional<QString> ed = ew.value("focusDate").isString()
                                                          ? std::optional<QString>(ew.value("focusDate").toString())
                                                          : std::nullopt;
                    const std::optional<int> er = ew.value("focusRank").isDouble()
                                                      ? std::optional<int>(ew.value("focusRank").toInt())
                                                      : std::nullopt;
                    QVERIFY2(writes[i].focusDate == ed, qPrintable(name + ": write date"));
                    QVERIFY2(writes[i].focusRank == er, qPrintable(name + ": write rank"));
                }
            } else if (op == QLatin1String("suggest")) {
                const QStringList ids = TopThree::suggest(activeTasks(c), now, windowDays, zone);
                QVERIFY2(ids == toStrings(exp.value("ids").toArray()), qPrintable(name + ": suggest ids"));
            } else if (op == QLatin1String("carryOver")) {
                const TopThree::CarryOver r = TopThree::carryOver(activeTasks(c), now, zone);
                const std::optional<QString> ef = exp.value("fromDate").isString()
                                                      ? std::optional<QString>(exp.value("fromDate").toString())
                                                      : std::nullopt;
                QVERIFY2(r.fromDate == ef, qPrintable(name + ": fromDate"));
                QVERIFY2(r.ids == toStrings(exp.value("ids").toArray()), qPrintable(name + ": carryOver ids"));
            } else if (op == QLatin1String("fromWire")) {
                const QJsonObject w = c.value("wire").toObject();
                const std::optional<QString> fd = w.value("focus_date").isString()
                                                      ? std::optional<QString>(w.value("focus_date").toString())
                                                      : std::nullopt;
                const std::optional<double> fr = w.value("focus_rank").isDouble()
                                                     ? std::optional<double>(w.value("focus_rank").toDouble())
                                                     : std::nullopt;
                const auto r = TopThree::fromWire(fd, fr);
                const std::optional<QString> ed = exp.value("focusDate").isString()
                                                      ? std::optional<QString>(exp.value("focusDate").toString())
                                                      : std::nullopt;
                const std::optional<int> er = exp.value("focusRank").isDouble()
                                                  ? std::optional<int>(exp.value("focusRank").toInt())
                                                  : std::nullopt;
                QVERIFY2(r.first == ed, qPrintable(name + ": focusDate"));
                QVERIFY2(r.second == er, qPrintable(name + ": focusRank"));
            } else if (op == QLatin1String("toWire")) {
                const QJsonObject t = c.value("task").toObject();
                const std::optional<QString> fd = t.value("focusDate").isString()
                                                      ? std::optional<QString>(t.value("focusDate").toString())
                                                      : std::nullopt;
                const std::optional<int> fr = t.value("focusRank").isDouble()
                                                  ? std::optional<int>(t.value("focusRank").toInt())
                                                  : std::nullopt;
                const auto r = TopThree::toWire(fd, fr);
                QVERIFY2(r.first == exp.value("focus_date").toString(), qPrintable(name + ": focus_date"));
                QVERIFY2(r.second == exp.value("focus_rank").toInt(), qPrintable(name + ": focus_rank"));
            } else if (op == QLatin1String("pushFocus")) {
                const auto readFocus = [](const QJsonObject &o) -> TopThree::FocusPair {
                    const std::optional<QString> fd = o.value("focusDate").isString()
                                                          ? std::optional<QString>(o.value("focusDate").toString())
                                                          : std::nullopt;
                    const std::optional<int> fr = o.value("focusRank").isDouble()
                                                      ? std::optional<int>(o.value("focusRank").toInt())
                                                      : std::nullopt;
                    return {fd, fr};
                };
                const TopThree::FocusPair payload = readFocus(c.value("payload").toObject());
                std::optional<TopThree::FocusPair> current;
                if (c.value("current").isObject())
                    current = readFocus(c.value("current").toObject());
                const auto r = TopThree::pushFocus(payload, current);
                if (exp.value("omit").toBool(false)) {
                    QVERIFY2(!r.has_value(), qPrintable(name + ": omit"));
                } else {
                    QVERIFY2(r.has_value(), qPrintable(name + ": has value"));
                    QVERIFY2(r->first == exp.value("focus_date").toString(), qPrintable(name + ": focus_date"));
                    QVERIFY2(r->second == exp.value("focus_rank").toInt(), qPrintable(name + ": focus_rank"));
                }
            } else if (op == QLatin1String("pullMerge")) {
                std::optional<int> storedContract;
                if (c.value("storedContract").isDouble())
                    storedContract = c.value("storedContract").toInt();
                std::optional<TopThree::SyncRow> local;
                if (c.value("local").isObject())
                    local = parseSyncRow(c.value("local").toObject());
                const TopThree::SyncRow remote = parseSyncRow(c.value("remote").toObject());
                const TopThree::PullResult r = TopThree::pullMerge(storedContract, c.value("tombstoned").toBool(false),
                                                                   local, remote);
                QVERIFY2(r.action == exp.value("action").toString(), qPrintable(name + ": action"));
                QVERIFY2(r.conflict == exp.value("conflict").toBool(), qPrintable(name + ": conflict"));
                if (exp.value("row").isNull() || exp.value("row").isUndefined()) {
                    QVERIFY2(!r.row.has_value(), qPrintable(name + ": row null"));
                } else {
                    const TopThree::SyncRow er = parseSyncRow(exp.value("row").toObject());
                    QVERIFY2(r.row == er, qPrintable(name + ": row"));
                }
            } else {
                QFAIL(qPrintable(name + ": unknown op " + op));
            }
        }
    }

    void weeklySweepMatchesTheSharedCorpus() {
        const QJsonObject doc = QJsonDocument::fromJson(
                                    read(QFINDTESTDATA("fixtures/cross-platform/sweep-corpus.json")))
                                    .object();
        QCOMPARE(doc.value("version").toInt(), 1);
        const QJsonArray cases = doc.value("cases").toArray();
        QCOMPARE(cases.size(), 74);

        const QDateTime defaultStamp = parseIsoDate(QStringLiteral("2026-11-07T00:00:00.000Z"));
        for (const QJsonValue &val : cases) {
            const QJsonObject c = val.toObject();
            const QString name = c.value("name").toString();
            const QString op = c.value("op").toString();
            const QTimeZone zone(c.value("zone").toString().toUtf8());
            QVERIFY2(zone.isValid(), qPrintable(name + ": zone"));
            const QDateTime now = parseIsoDate(c.value("now").toString());
            QVERIFY2(now.isValid(), qPrintable(name + ": now"));
            std::optional<int> windowDays;
            if (c.value("windowDays").isDouble())
                windowDays = c.value("windowDays").toInt();
            const QJsonObject exp = c.value("expect").toObject();

            if (op == QLatin1String("cards")) {
                QList<Task> tasks;
                for (const QJsonValue &tv : c.value("tasks").toArray()) {
                    const QJsonObject t = tv.toObject();
                    const QString loc = t.value("location").isString() ? t.value("location").toString()
                                                                       : QStringLiteral("active");
                    if (loc != QLatin1String("active"))
                        continue;
                    Task task;
                    task.id = t.value("id").toString();
                    task.title = task.id;
                    task.urgent = t.value("urgent").toBool(false);
                    task.important = t.value("important").toBool(false);
                    task.completed = t.value("completed").toBool(false);
                    task.createdAt = t.value("createdAt").isString() ? parseIsoDate(t.value("createdAt").toString())
                                                                     : defaultStamp;
                    task.updatedAt = t.value("updatedAt").isString() ? parseIsoDate(t.value("updatedAt").toString())
                                                                     : defaultStamp;
                    if (t.value("dueDate").isString())
                        task.dueDate = parseIsoDate(t.value("dueDate").toString());
                    if (t.value("savedAt").isString())
                        task.savedAt = parseIsoDate(t.value("savedAt").toString());
                    tasks << task;
                }
                const QList<WeeklySweep::Card> cards = WeeklySweep::cards(tasks, now, windowDays, zone);
                const QJsonArray expCards = exp.value("cards").toArray();
                QVERIFY2(cards.size() == expCards.size(), qPrintable(name + ": cards size"));
                for (int i = 0; i < cards.size(); ++i) {
                    const QJsonObject ec = expCards[i].toObject();
                    QVERIFY2(cards[i].id == ec.value("id").toString(), qPrintable(name + ": card id"));
                    QVERIFY2(WeeklySweep::reasonId(cards[i].reason) == ec.value("reason").toString(),
                             qPrintable(name + ": card reason"));
                }
            } else if (op == QLatin1String("entryShown")) {
                const QDateTime swept = c.value("lastSweptAt").isString()
                                            ? parseIsoDate(c.value("lastSweptAt").toString())
                                            : QDateTime();
                const bool shown = WeeklySweep::entryShown(swept, c.value("cardCount").toInt(0), now, zone);
                QVERIFY2(shown == exp.value("shown").toBool(), qPrintable(name + ": shown"));
            } else if (op == QLatin1String("nextReminder")) {
                const QJsonObject r = c.value("reminder").toObject();
                const QStringList parts = r.value("time").toString().split(QLatin1Char(':'));
                QCOMPARE(parts.size(), 2);
                const WeeklySweep::Reminder rem{r.value("enabled").toBool(), r.value("weekday").toInt(),
                                                parts[0].toInt(), parts[1].toInt()};
                const QDateTime fire = WeeklySweep::nextReminder(rem, now, zone);
                if (exp.value("fire").isNull()) {
                    QVERIFY2(!fire.isValid(), qPrintable(name + ": fire null"));
                } else {
                    const QDateTime expFire = parseIsoDate(exp.value("fire").toString());
                    QVERIFY2(fire.isValid() && fire.toMSecsSinceEpoch() == expFire.toMSecsSinceEpoch(),
                             qPrintable(name + ": fire " + isoDate(fire) + " vs " + isoDate(expFire)));
                }
            } else {
                QFAIL(qPrintable(name + ": unknown op " + op));
            }
        }

        // SweepSession skips cards that stopped qualifying and stamps end only once reached.
        SweepSession emptySession;
        QVERIFY(emptySession.isFinished());
        QVERIFY(!emptySession.reachedEnd());

        SweepSession session({{QStringLiteral("a"), WeeklySweep::Reason::Overdue},
                              {QStringLiteral("b"), WeeklySweep::Reason::Stale},
                              {QStringLiteral("c"), WeeklySweep::Reason::Saved}});
        QCOMPARE(session.index(), 0);
        QCOMPARE(session.total(), 3);
        session.settle({QStringLiteral("b"), QStringLiteral("c")});
        QCOMPARE(session.current()->id, QStringLiteral("b"));
        QCOMPARE(session.index(), 1);
        session.advance();
        QCOMPARE(session.current()->id, QStringLiteral("c"));
        QVERIFY(!session.reachedEnd());
        session.advance();
        QVERIFY(session.isFinished());
        QVERIFY(session.reachedEnd());
    }

    void analyticsSummarizesActiveTasksWithoutSavedOrStreaks() {
        const QTimeZone zone("America/Chicago");
        const QDateTime now = parseIsoDate(QStringLiteral("2026-11-08T16:00:00.000Z")); // 2026-11-08 10:00 CST

        Task activeQ1 = taskOf("q1", "Ship release");
        activeQ1.urgent = true;
        activeQ1.important = true;
        activeQ1.createdAt = parseIsoDate(QStringLiteral("2026-11-07T15:00:00.000Z"));
        activeQ1.dueDate = parseIsoDate(QStringLiteral("2026-11-06T15:00:00.000Z")); // overdue
        activeQ1.tags = {QStringLiteral("ops"), QStringLiteral("ship")};
        activeQ1.estimatedMinutes = 60;
        activeQ1.timeEntries = {{QStringLiteral("e1"),
                                 parseIsoDate(QStringLiteral("2026-11-07T15:00:00.000Z")),
                                 parseIsoDate(QStringLiteral("2026-11-07T15:45:00.000Z")),
                                 std::nullopt}};

        Task doneQ1 = taskOf("q1-done", "Write changelog");
        doneQ1.urgent = true;
        doneQ1.important = true;
        doneQ1.completed = true;
        doneQ1.createdAt = parseIsoDate(QStringLiteral("2026-11-08T14:00:00.000Z"));
        doneQ1.completedAt = parseIsoDate(QStringLiteral("2026-11-08T15:00:00.000Z"));
        doneQ1.tags = {QStringLiteral("ship")};

        Task dueTodayQ2 = taskOf("q2", "Plan sprint");
        dueTodayQ2.urgent = false;
        dueTodayQ2.important = true;
        dueTodayQ2.createdAt = parseIsoDate(QStringLiteral("2026-11-08T13:00:00.000Z"));
        dueTodayQ2.dueDate = parseIsoDate(QStringLiteral("2026-11-08T20:00:00.000Z")); // today

        Task savedItem = taskOf("saved", "Read RFC");
        savedItem.urgent = true;
        savedItem.important = true;
        savedItem.savedAt = now;
        savedItem.tags = {QStringLiteral("reading")};

        const Analytics::DashboardStats stats = Analytics::compute({activeQ1, doneQ1, dueTodayQ2, savedItem}, 7, now,
                                                                   zone);
        QCOMPARE(stats.active, 2);
        QCOMPARE(stats.completed, 1);
        QCOMPARE(Analytics::percentInt(stats.completionRate), 33);
        QCOMPARE(stats.completedToday, 1);
        QCOMPARE(stats.completedThisWeek, 1);
        QCOMPARE(stats.currentStreak, 1);
        QCOMPARE(stats.longestStreak, 1);
        QCOMPARE(stats.last7Days.size(), 7);
        QVERIFY(stats.last7Days.last());
        QVERIFY(!stats.last7Days.first());
        QCOMPARE(stats.trackedTotalMinutes, 45);
        QCOMPARE(stats.estimatedTotalMinutes, 60);
        QCOMPARE(stats.overdueCount, 1);
        QCOMPARE(stats.dueTodayCount, 1);
        QCOMPARE(stats.dueThisWeekCount, 1);
        QCOMPARE(stats.trend.size(), 7);
        QCOMPARE(stats.trend.last().created, 2);
        QCOMPARE(stats.trend.last().completed, 1);
        QCOMPARE(stats.quadrantStats[0].total, 2);
        QCOMPARE(stats.quadrantStats[0].completed, 1);
        QCOMPARE(stats.minutesByQuadrant[0], 45);
        QCOMPARE(stats.topTags.size(), 2); // "reading" excluded because savedItem is Saved
        QCOMPARE(stats.topTags[0].tag, QStringLiteral("ship"));
        QCOMPARE(stats.topTags[0].count, 2);
        QCOMPARE(stats.topTags[0].completed, 1);
        QCOMPARE(stats.upcoming.size(), 1);
        QCOMPARE(stats.upcoming[0].id, QStringLiteral("q2"));
    }

    void savedTopThreeEscalationSweepAndDuplicateWorkTogether() {
        QDateTime clock = parseIsoDate(QStringLiteral("2026-11-08T15:00:00.000Z"));
        TaskStore store(":memory:", [&] {
            clock = clock.addSecs(1);
            return clock;
        });
        store.setTimeZone(QTimeZone("America/Chicago"));
        Backend backend(&store);

        // Capture two tasks: one Schedule task due tomorrow (escalating), one Eliminate reading task.
        QCOMPARE(backend.capture(QStringLiteral("Prepare roadmap * #plan")), QString());
        const QString roadmapId = backend.selectedId();
        QCOMPARE(saveWith(backend, roadmapId, {{"dueDate", QStringLiteral("2026-11-09")}}), QString());

        QCOMPARE(backend.capture(QStringLiteral("Read paper #reading https://example.com/paper")), QString());
        const QString paperId = backend.selectedId();

        // Running timer blocks Move to Saved; stopping it allows saving, and Undo restores it.
        backend.toggleTimer(paperId);
        backend.moveToSaved(paperId);
        QVERIFY(!store.task(paperId)->savedAt.isValid());
        backend.toggleTimer(paperId);
        backend.moveToSaved(paperId);
        QVERIFY(store.task(paperId)->savedAt.isValid());
        auto *savedModel = qobject_cast<ShelfModel *>(backend.saved());
        QVERIFY(savedModel);
        QCOMPARE(savedModel->totalCount(), 1);
        // Saved items cannot be completed directly, and appear in search marked saved.
        QVERIFY(!store.setCompleted(paperId, true).has_value());
        const QVariantList found = backend.find(QStringLiteral("paper"));
        QCOMPARE(found.size(), 1);
        QVERIFY(found.first().toMap().value("saved").toBool());

        backend.undo();
        QVERIFY(!store.task(paperId)->savedAt.isValid());
        backend.redo();
        QVERIFY(store.task(paperId)->savedAt.isValid());

        // Edit saved notes and return to matrix into Do First with a due date.
        QCOMPARE(backend.saveSavedNotes(paperId, QStringLiteral("Key takeaway\nhttps://example.com/paper")), QString());
        QCOMPARE(store.task(paperId)->description, QStringLiteral("Key takeaway\nhttps://example.com/paper"));
        QCOMPARE(backend.returnSavedToMatrix(paperId, 0, QStringLiteral("2026-11-10"), QString()), QString());
        QVERIFY(!store.task(paperId)->savedAt.isValid());
        QCOMPARE(store.task(paperId)->quadrant(), Quadrant::DoFirst);

        // Escalation: roadmapId is Schedule due tomorrow -> escalates toward Do First (0).
        QCOMPARE(backend.editorEscalationTarget(1, QStringLiteral("2026-11-09"), false, false), 0);
        backend.setEscalationWindow(0);
        QCOMPARE(backend.editorEscalationTarget(1, QStringLiteral("2026-11-09"), false, false), -1);
        backend.setEscalationWindow(2);
        backend.markUrgent(roadmapId);
        QCOMPARE(store.task(roadmapId)->quadrant(), Quadrant::DoFirst);

        // Top Three: add both tasks, reorder them, and verify tidy conflict resolution.
        backend.addToToday(roadmapId);
        backend.addToToday(paperId);
        QCOMPARE(backend.todayPicks().size(), 2);
        QCOMPARE(backend.todayPicks().at(0).toMap().value("id").toString(), roadmapId);
        backend.moveTodayPick(paperId, -1);
        QCOMPARE(backend.todayPicks().at(0).toMap().value("id").toString(), paperId);

        // Duplicate creates an independent active copy with no today pick or tracked time.
        backend.duplicateTask(paperId);
        const QString copyId = backend.selectedId();
        QVERIFY(copyId != paperId);
        QVERIFY(store.task(copyId)->title.startsWith(QLatin1String("Copy of ")));
        QVERIFY(!store.task(copyId)->focusDate.has_value());
        QVERIFY(store.task(copyId)->timeEntries.isEmpty());

        // Weekly sweep session & dashboard stats.
        QCOMPARE(saveWith(backend, copyId, {{"dueDate", QStringLiteral("2026-11-01")}}), QString());
        QVERIFY(backend.sweepCandidateCount() >= 1);
        QVERIFY(backend.sweepEntryShown());
        backend.startSweep();
        QVERIFY(backend.sweepCard().value("open").toBool());
        QVERIFY(!backend.sweepCard().value("finished").toBool());
        backend.sweepComplete();
        backend.finishSweep();
        QVERIFY(store.lastSweptAt().isValid());
        QVERIFY(!backend.sweepEntryShown());

        const QVariantMap dash = backend.dashboardStats();
        QCOMPARE(dash.value("active").toInt(), 2);
        QCOMPARE(dash.value("completed").toInt(), 1);

        // Explicit quadrant override on capture, full new-task composer draft,
        // subtask toggling, detail inspector, and share/clipboard formatting.
        QCOMPARE(backend.capture(QStringLiteral("Follow up with vendor #vendor"), 2), QString());
        const QString vendorId = backend.selectedId();
        QCOMPARE(store.task(vendorId)->quadrant(), Quadrant::Delegate);

        const QVariantMap blank = backend.blankTask(QStringLiteral("Draft release notes * #docs https://example.com/notes"), 0);
        QCOMPARE(blank.value("title").toString(), QStringLiteral("Draft release notes"));
        QCOMPARE(blank.value("note").toString(), QStringLiteral("https://example.com/notes"));
        QCOMPARE(blank.value("tags").toString(), QStringLiteral("docs"));
        QVERIFY(blank.value("urgent").toBool());
        QVERIFY(blank.value("important").toBool());

        QVariantMap createDraft = blank;
        createDraft["dueDate"] = QStringLiteral("2026-11-12");
        createDraft["dueTime"] = QStringLiteral("14:30");
        createDraft["typedSubtask"] = QStringLiteral("Proofread summary");
        createDraft["estimate"] = QStringLiteral("45");
        QCOMPARE(backend.createTask(createDraft), QString());
        const QString notesId = backend.selectedId();
        QVERIFY(store.task(notesId).has_value());
        QCOMPARE(store.task(notesId)->subtasks.size(), 1);
        const QString subId = store.task(notesId)->subtasks.first().id;
        QVERIFY(!store.task(notesId)->subtasks.first().completed);

        backend.setInspectedId(notesId);
        QCOMPARE(backend.inspectedTask().value("subtasksDone").toInt(), 0);
        backend.toggleSubtask(notesId, subId);
        QVERIFY(store.task(notesId)->subtasks.first().completed);
        QCOMPARE(backend.inspectedTask().value("subtasksDone").toInt(), 1);
        backend.undo();
        QVERIFY(!store.task(notesId)->subtasks.first().completed);
        QCOMPARE(backend.inspectedTask().value("subtasksDone").toInt(), 0);
        backend.redo();
        QVERIFY(store.task(notesId)->subtasks.first().completed);

        // Editor snoozeMinutes in save() sets or clears snoozedUntil.
        QCOMPARE(saveWith(backend, notesId, {{"snoozeMinutes", 60}}), QString());
        QVERIFY(store.task(notesId)->snoozedUntil.isValid());
        QCOMPARE(saveWith(backend, notesId, {{"snoozeMinutes", 0}}), QString());
        QVERIFY(!store.task(notesId)->snoozedUntil.isValid());

        const QString formatted = backend.formatTaskDetails(notesId);
        QVERIFY(formatted.contains(QStringLiteral("Task: Draft release notes")));
        QVERIFY(formatted.contains(QStringLiteral("Tags: docs")));
        QVERIFY(formatted.contains(QStringLiteral("☑ Proofread summary")));
        backend.copyTaskDetails(notesId);
        if (QGuiApplication::clipboard())
            QCOMPARE(QGuiApplication::clipboard()->text(), formatted);
        QVERIFY(backend.isValidShareEmail(QString()));
        QVERIFY(backend.isValidShareEmail(QStringLiteral("team@example.com")));
        QVERIFY(!backend.isValidShareEmail(QStringLiteral("invalid-email")));

        // Live matrix search & caption, multi-line paste capture, weekly sweep
        // reminder firing, and local storage summary.
        QCOMPARE(backend.captureLines(QStringLiteral("First pasted !! #batch\nSecond pasted * #batch\nThird pasted")), QString());
        QCOMPARE(backend.matrixCaption().value("isFiltered").toBool(), false);
        const int beforeFilterTotal = backend.matrixCaption().value("total").toInt();
        QVERIFY(beforeFilterTotal >= 5);
        backend.setMatrixSearch(QStringLiteral("batch"));
        QVERIFY(backend.matrixCaption().value("isFiltered").toBool());
        QCOMPARE(backend.matrixCaption().value("matchCount").toInt(), 2);
        backend.setMatrixSearch(QString());
        // Undo removes all three pasted lines in one step.
        const int countAfterPaste = backend.taskCount();
        backend.undo();
        QCOMPARE(backend.taskCount(), countAfterPaste - 3);
        // Over-80-char line or >20 lines is rejected up front without partial writes.
        const QString over80 = QStringLiteral("Good line\n") + QString(85, QLatin1Char('x'));
        QVERIFY(backend.captureLines(over80).contains(QStringLiteral("Line 2")));
        QCOMPARE(backend.taskCount(), countAfterPaste - 3);
        QStringList twentyOne;
        for (int i = 0; i < 21; ++i)
            twentyOne << QStringLiteral("Item %1").arg(i);
        QVERIFY(backend.captureLines(twentyOne.join(QLatin1Char('\n'))).contains(QStringLiteral("20")));

        // Storage summary accounts for live, archived, and trashed tasks.
        const QVariantMap storage = backend.storageSummary();
        QCOMPARE(storage.value("totalTasks").toInt(),
                 static_cast<int>(store.tasks().size() + store.archived().size() + store.trashed().size()));
        QVERIFY(storage.value("estimatedBytes").toLongLong() > 0);

        // Weekly sweep reminder fires once within the 1-hour window when candidates exist.
        // clock is 2026-11-08 ~15:00 UTC = Sunday 09:00 CST (weekday 7, 09:00).
        RecordingNotifier sweepNotifier;
        Backend notifiedBackend(&store, nullptr, &sweepNotifier);
        QCOMPARE(saveWith(notifiedBackend, vendorId, {{"dueDate", QStringLiteral("2026-11-01")}}), QString());
        notifiedBackend.setSweepReminderWeekday(7);
        QCOMPARE(notifiedBackend.setSweepReminderTime(QStringLiteral("09:00")), QString());
        notifiedBackend.setSweepReminderEnabled(true);
        QCOMPARE(sweepNotifier.shown.size(), 1);
        QCOMPARE(sweepNotifier.shown.first().taskId, QStringLiteral("__weekly_sweep__"));
        // Re-checking in the same slot does not duplicate the notification.
        notifiedBackend.checkSweepReminder();
        QCOMPARE(sweepNotifier.shown.size(), 1);

        // Standalone local erase wipes everything cleanly, including sweep reminder.
        backend.eraseLocalData();
        QVERIFY(store.tasks().isEmpty());
        QVERIFY(!store.sweepReminder().enabled);
        QVERIFY(backend.inspectedTask().isEmpty());
    }

    void headlessCliDrivesTheStoreAndInstallsTheSkill() {
        QTemporaryDir dir;
        const QString dbPath = dir.filePath("cli.sqlite");
        auto runJson = [&](const QStringList &args, QJsonDocument *docOut = nullptr, QString *errOut = nullptr) -> int {
            QString outText, errText;
            QTextStream out(&outText), err(&errText);
            QStringList full{QStringLiteral("--data"), dbPath, QStringLiteral("--json")};
            full << args;
            const int code = Cli::run(full, &out, &err);
            out.flush();
            err.flush();
            if (docOut && code == 0)
                *docOut = QJsonDocument::fromJson(outText.toUtf8());
            if (errOut)
                *errOut = errText;
            return code;
        };

        // Add a Q1 task picked for today, with a subtask and due date.
        QJsonDocument addedDoc;
        QCOMPARE(runJson({"add", "Prepare release !! #ship https://example.com/rel", "--due", "2020-01-01",
                          "--subtask", "Tag repo", "--today"},
                         &addedDoc),
                 0);
        const QString taskId = addedDoc.object().value("id").toString();
        QVERIFY(!taskId.isEmpty());
        QCOMPARE(addedDoc.object().value("quadrantKey").toString(), QStringLiteral("do-first"));
        QCOMPARE(addedDoc.object().value("todayRank").toInt(), 1);
        QVERIFY(addedDoc.object().value("overdue").toBool());

        // Toggle subtask 1 and start timer via prefix ID.
        const QString prefix = taskId.left(5);
        QCOMPARE(runJson({"subtask", prefix, "1"}, &addedDoc), 0);
        QVERIFY(addedDoc.object().value("subtasks").toArray().first().toObject().value("completed").toBool());
        QCOMPARE(runJson({"timer", prefix}, &addedDoc), 0);
        QVERIFY(addedDoc.object().value("running").toBool());

        // Status reports active/overdue counts, runningTimer, and todayPicks.
        QJsonDocument statusDoc;
        QCOMPARE(runJson({"status"}, &statusDoc), 0);
        QCOMPARE(statusDoc.object().value("active").toInt(), 1);
        QCOMPARE(statusDoc.object().value("overdue").toInt(), 1);
        QCOMPARE(statusDoc.object().value("runningTimer").toObject().value("id").toString(), taskId);
        QCOMPARE(statusDoc.object().value("todayPicks").toArray().size(), 1);

        // Stop timer (by explicit id and globally), list, show, complete, stats, export, and delete.
        QCOMPARE(runJson({"timer", "stop", prefix}, &addedDoc), 0);
        QVERIFY(!addedDoc.object().value("running").toBool());
        QCOMPARE(runJson({"timer", "start", prefix}, &addedDoc), 0);
        QVERIFY(addedDoc.object().value("running").toBool());
        QCOMPARE(runJson({"timer", "stop"}, &addedDoc), 0);
        QCOMPARE(addedDoc.object().value("stoppedCount").toInt(), 1);

        // Base64Url task IDs starting with '-' are never misparsed as CLI flags.
        {
            TaskStore directStore(dbPath);
            Task hyphen;
            hyphen.id = QStringLiteral("-hyphen_base64_id");
            hyphen.title = QStringLiteral("Hyphen ID task");
            QVERIFY(directStore.add(hyphen).has_value());
        }
        QCOMPARE(runJson({"complete", "-hyphen_base64_id"}, &addedDoc), 0);
        QVERIFY(addedDoc.object().value("task").toObject().value("completed").toBool());
        QCOMPARE(runJson({"delete", "-hyphen_base64_id"}, &addedDoc), 0);

        QJsonDocument listDoc;
        QCOMPARE(runJson({"list", "--view", "overdue"}, &listDoc), 0);
        QCOMPARE(listDoc.array().size(), 1);

        QJsonDocument showDoc;
        QCOMPARE(runJson({"show", taskId}, &showDoc), 0);
        QCOMPARE(showDoc.object().value("title").toString(), QStringLiteral("Prepare release"));

        QCOMPARE(runJson({"complete", taskId}, &addedDoc), 0);
        QVERIFY(addedDoc.object().value("task").toObject().value("completed").toBool());

        QJsonDocument statsDoc;
        QCOMPARE(runJson({"stats", "--days", "7"}, &statsDoc), 0);
        QCOMPARE(statsDoc.object().value("completed").toInt(), 1);

        const QString backupFile = dir.filePath("export.json");
        QCOMPARE(runJson({"export", backupFile}, &addedDoc), 0);
        QVERIFY(QFileInfo::exists(backupFile));

        QCOMPARE(runJson({"delete", taskId}, &addedDoc), 0);
        QVERIFY(addedDoc.object().value("deleted").toBool());

        // Errors exit 1 and write to stderr.
        QString errText;
        QCOMPARE(runJson({"show", "nonexistent"}, nullptr, &errText), 1);
        QVERIFY(errText.contains(QStringLiteral("No task found")));

        // `gsd skill install` writes SKILL.md and links it for Claude.
        const QString agentsRoot = dir.filePath("agents-skills");
        const QString claudeRoot = dir.filePath("claude-skills");
        QJsonDocument skillDoc;
        QCOMPARE(runJson({"skill", "install", "--dir", agentsRoot, "--claude-dir", claudeRoot}, &skillDoc), 0);
        QVERIFY(QFileInfo::exists(agentsRoot + "/gsd/SKILL.md"));
        QVERIFY(QFileInfo(claudeRoot + "/gsd").isSymLink());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        TaskStore store(":memory:");
        AnsweringPicker picker;
        RecordingNotifier notifier;
        RecordingWakeTimer wake;
        Backend backend(&store, &picker, &notifier, &wake);
        // The sync, against a server on this machine, with a browser that
        // only notes where it was sent.
        PocketBaseStub pocketbase;
        StubServer stub(pocketbase.handler());
        MemoryTokenStore tokens;
        QList<QUrl> browsed;
        SyncCoordinator::Options syncing;
        syncing.baseUrl = stub.url();
        syncing.tokens = &tokens;
        syncing.openBrowser = [&](const QUrl &page) {
            browsed << page;
            return true;
        };
        syncing.debounceMs = 20;
        syncing.throttleMs = 0;
        syncing.realtime = false;
        SyncCoordinator sync(&store, syncing);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("sync", &sync);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        sync.start();

        // N takes the keyboard to the capture bar, and Return files the task.
        auto *capture = item(window->contentItem(), "capture");
        auto *landing = item(window->contentItem(), "captureQuadrant");
        QVERIFY(capture && landing);
        QCOMPARE(landing->property("text").toString(), QString("Auto"));
        QTest::keyClick(window, Qt::Key_N);
        QTRY_VERIFY(capture->property("activeFocus").toBool());
        type(window, "Ship the deck !!");
        QCOMPARE(landing->property("text").toString(), QString("Do First"));
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(backend.taskCount(), 1);
        QCOMPARE(capture->property("text").toString(), QString());
        // The field keeps the keyboard, so a letter is text and not a shortcut.
        type(window, "Quiet day");
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(backend.taskCount(), 2);

        auto *doFirst = item(window->contentItem(), "pane0");
        QVERIFY(doFirst);
        QVERIFY(item(doFirst, "list") && item(doFirst, "count"));
        QCOMPARE(item(doFirst, "list")->property("count").toInt(), 1);
        QCOMPARE(item(doFirst, "count")->property("text").toString(), QString("1"));
        auto *eliminate = item(window->contentItem(), "pane3");
        QVERIFY(eliminate && item(eliminate, "list"));
        QCOMPARE(item(eliminate, "list")->property("count").toInt(), 1);

        // Escape hands the keyboard back to the matrix.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!capture->property("activeFocus").toBool());
        backend.select(QString());
        QTest::keyClick(window, Qt::Key_Down);
        const QString id = backend.selectedId();
        QCOMPARE(store.task(id)->title, QString("Ship the deck"));
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(store.task(id)->completed);
        QCOMPARE(item(doFirst, "count")->property("text").toString(), QString("0"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!store.task(id)->completed);
        QTest::keyClick(window, Qt::Key_2);
        QCOMPARE(store.task(id)->quadrant(), Quadrant::Schedule);

        // Enter opens the editor on the task; Ctrl+Return saves it.
        auto *editor = window->findChild<QObject *>("editor");
        QVERIFY(editor);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *title = editor->findChild<QObject *>("editorTitle");
        QVERIFY(title);
        QCOMPARE(title->property("text").toString(), QString("Ship the deck"));
        QTRY_VERIFY(title->property("activeFocus").toBool());
        type(window, " now");
        // While the editor is open a D is a letter, never a delete.
        QTest::keyClick(window, Qt::Key_D);
        QCOMPARE(backend.taskCount(), 2);
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(store.task(id)->title, QString("Ship the deck nowd"));

        // In the editor again: a due date from the quick choices, a repeat,
        // and a subtask typed and entered, which adds it and saves nothing.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *date = editor->findChild<QObject *>("editorDate");
        auto *today = editor->findChild<QObject *>("dueToday");
        // The repeat choices come from a repeater, so they are found by
        // where they are drawn rather than by who made them.
        auto *form = editor->property("contentItem").value<QQuickItem *>();
        QVERIFY(form);
        auto *weekly = item(form, "repeat-weekly");
        auto *subtask = editor->findChild<QObject *>("editorSubtask");
        auto *confirm = editor->findChild<QObject *>("editorConfirm");
        QVERIFY(date && today && weekly && subtask && confirm);
        QVERIFY(editor->findChild<QObject *>("dueNone"));
        QVERIFY(editor->findChild<QObject *>("dueNone")->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(today, "clicked"));
        QCOMPARE(date->property("text").toString(), store.today().toString(Qt::ISODate));
        QVERIFY(today->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(weekly, "clicked"));
        QVERIFY(weekly->property("on").toBool());
        QVERIFY(item(form, "repeat-none"));
        QVERIFY(!item(form, "repeat-none")->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(subtask, "forceActiveFocus"));
        QTRY_VERIFY(subtask->property("activeFocus").toBool());
        type(window, "Print it");
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(editor->property("opened").toBool());
        QCOMPARE(subtask->property("text").toString(), QString());
        QVERIFY(store.task(id)->subtasks.isEmpty());
        // One more is left typed and never entered: Save adds it too.
        type(window, "Bind it");

        // Escape with changes to lose asks first, and Escape again keeps editing.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(confirm->property("visible").toBool());
        QVERIFY(editor->property("opened").toBool());
        snap(window, "editor-confirm");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!confirm->property("visible").toBool());
        QVERIFY(editor->property("opened").toBool());
        QTRY_VERIFY(subtask->property("activeFocus").toBool());
        // Ctrl+S saves from wherever the keyboard is.
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QVERIFY(editor->findChild<QObject *>("editorProblem"));
        QCOMPARE(editor->findChild<QObject *>("editorProblem")->property("text").toString(), QString());
        QTRY_VERIFY(!editor->property("visible").toBool());
        const Task planned = *store.task(id);
        QCOMPARE(DueTime::dateOf(planned.dueDate, store.timeZone()), store.today());
        QVERIFY(!DueTime::timeOf(planned.dueDate, store.timeZone()).has_value());
        QCOMPARE(planned.recurrence, QString("weekly"));
        QCOMPARE(planned.subtasks.size(), 2);
        QCOMPARE(planned.subtasks[1].title, QString("Bind it"));
        // Its row in the matrix says all three.
        auto *schedule = item(window->contentItem(), "pane1");
        QVERIFY(schedule);
        QTRY_VERIFY(item(schedule, "due") && item(schedule, "repeats") && item(schedule, "progress"));
        QCOMPARE(item(schedule, "due")->property("text").toString(), QString("Due today"));
        QCOMPARE(item(schedule, "repeats")->property("text").toString(), QString("Weekly"));
        QCOMPARE(item(schedule, "progress")->property("text").toString(), QString("0/2"));

        // Asked the same after another change, Discard closes with nothing saved.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        QTRY_VERIFY(title->property("activeFocus").toBool());
        // In the note Return is a new line, and Ctrl+Return would still save.
        QVERIFY(QMetaObject::invokeMethod(editor->findChild<QObject *>("editorNote"), "forceActiveFocus"));
        type(window, "x");
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(editor->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(confirm->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(editor->findChild<QObject *>("editorDiscard"), "clicked"));
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(store.task(id)->title, QString("Ship the deck nowd"));
        QCOMPARE(store.task(id)->description, QString());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *note = editor->findChild<QObject *>("editorNote");
        QVERIFY(note);
        QVERIFY(QMetaObject::invokeMethod(note, "forceActiveFocus"));
        // Tab moves on from the note and back, rather than writing a tab.
        QTest::keyClick(window, Qt::Key_Tab);
        QVERIFY(editor->findChild<QObject *>("editorUrgent"));
        QVERIFY(editor->findChild<QObject *>("editorUrgent")->property("activeFocus").toBool());
        QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(note->property("activeFocus").toBool());
        type(window, "Bring copies");
        // Subtasks answer the keyboard: back from the new-subtask field to
        // the last one, Alt+Up moves it first, and Delete on the other
        // removes it.
        QVERIFY(QMetaObject::invokeMethod(subtask, "forceActiveFocus"));
        QTest::keyClick(window, Qt::Key_Backtab, Qt::ShiftModifier);
        QTest::keyClick(window, Qt::Key_Up, Qt::AltModifier);
        QTest::keyClick(window, Qt::Key_Tab);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(subtask->property("activeFocus").toBool());
        QCOMPARE(backend.taskCount(), 2);
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(store.task(id)->description, QString("Bring copies"));
        QCOMPARE(store.task(id)->subtasks.size(), 1);
        QCOMPARE(store.task(id)->subtasks.first().title, QString("Bind it"));

        // Delete says what went, and Ctrl+Z brings it back.
        auto *notice = item(window->contentItem(), "notice");
        QVERIFY(notice);
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(backend.taskCount(), 1);
        QVERIFY(notice->property("text").toString().contains("Ship the deck nowd"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(backend.taskCount(), 2);

        // The Save caption reads on the accent: black on the fallback yellow.
        auto *button = editor->findChild<QObject *>("editorSave");
        QVERIFY(button);
        auto *caption = button->property("contentItem").value<QQuickItem *>();
        QVERIFY(caption);
        QCOMPARE(caption->property("color").value<QColor>(), theme.accentForeground());

        // Ctrl+K opens the palette on its commands; typing finds the task,
        // and Return opens it in the editor.
        auto *palette = window->findChild<QObject *>("palette");
        auto *paletteList = window->findChild<QObject *>("paletteList");
        auto *paletteField = window->findChild<QObject *>("paletteField");
        QVERIFY(palette && paletteList && paletteField);
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        // Every command, the one about reminding with the app closed among
        // them, since this window has a wake timer, and of the sync's the
        // one that fits: signing in.
        QCOMPARE(paletteList->property("count").toInt(), 29);
        QTRY_VERIFY(paletteField->property("activeFocus").toBool());
        type(window, "DECK");
        QCOMPARE(paletteList->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        QCOMPARE(title->property("text").toString(), QString("Ship the deck nowd"));
        QCOMPARE(backend.selectedId(), id);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(backend.taskCount(), 2);

        // A search with no match says so; a command runs from the palette.
        QTest::keyClick(window, Qt::Key_Slash);
        QTRY_VERIFY(palette->property("opened").toBool());
        type(window, "zzz");
        QCOMPARE(paletteList->property("count").toInt(), 0);
        QVERIFY(window->findChild<QObject *>("paletteEmpty"));
        QVERIFY(window->findChild<QObject *>("paletteEmpty")->property("visible").toBool());
        for (int i = 0; i < 3; ++i)
            QTest::keyClick(window, Qt::Key_Backspace);
        type(window, "hide");
        QCOMPARE(paletteList->property("count").toInt(), 1);
        QVERIFY(backend.showCompleted());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!backend.showCompleted());
        QTRY_VERIFY(!palette->property("visible").toBool());

        // Ctrl+O reads the chosen backup and asks before anything changes;
        // Escape answers no.
        auto *importDialog = window->findChild<QObject *>("importDialog");
        QVERIFY(importDialog);
        picker.answer = QUrl::fromLocalFile(QFINDTESTDATA("fixtures/cross-platform/web-backup-2.1.0.json"));
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        QTRY_VERIFY(importDialog->property("opened").toBool());
        auto *importFile = importDialog->findChild<QObject *>("importFile");
        auto *importCount = importDialog->findChild<QObject *>("importCount");
        auto *importReplaceNote = importDialog->findChild<QObject *>("importReplaceNote");
        QVERIFY(importFile && importCount && importReplaceNote);
        QCOMPARE(importFile->property("text").toString(), QString("web-backup-2.1.0.json"));
        QCOMPARE(importCount->property("text").toString(), QString("2 tasks in this file."));
        QVERIFY(importReplaceNote->property("text").toString().contains("2 tasks"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QVERIFY(backend.pendingImport().isEmpty());
        QCOMPARE(backend.taskCount(), 2);

        // Asked again, Merge adds the file's tasks and says so.
        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier);
        QTRY_VERIFY(importDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(importDialog->findChild<QObject *>("importMerge"), "clicked"));
        QTRY_VERIFY(!importDialog->property("visible").toBool());
        QCOMPARE(backend.taskCount(), 4);
        QVERIFY(notice->property("text").toString().startsWith("2 tasks imported."));

        // The editor offers a reminder once the task has a date, and Down
        // on it picks the next one along.
        if (store.task(id)->completed)
            backend.toggleCompleted(id);
        backend.select(id);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *reminder = editor->findChild<QObject *>("editorReminder");
        QVERIFY(reminder);
        date->setProperty("text", "");
        QTRY_VERIFY(!reminder->property("visible").toBool());
        date->setProperty("text", "2031-05-06");
        QTRY_VERIFY(reminder->property("visible").toBool());
        QCOMPARE(reminder->property("currentValue").toInt(), 15);
        QCOMPARE(reminder->property("displayText").toString(), QString("Reminder: 15 minutes before"));
        QVERIFY(QMetaObject::invokeMethod(reminder, "forceActiveFocus"));
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(reminder->property("currentValue").toInt(), 30);
        snap(window, "editor-reminder");
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(store.task(id)->notifyBefore, std::optional<int>(30));
        QVERIFY(store.task(id)->notificationEnabled);

        // Z asks how long to snooze, and a number answers: 3 is an hour.
        auto *snoozeMenu = window->findChild<QObject *>("snooze");
        QVERIFY(snoozeMenu);
        QTest::keyClick(window, Qt::Key_Z);
        QTRY_VERIFY(snoozeMenu->property("opened").toBool());
        auto *snoozeList = snoozeMenu->findChild<QObject *>("snoozeList");
        QVERIFY(snoozeList);
        QCOMPARE(snoozeList->property("count").toInt(), 6);
        QTRY_VERIFY(snoozeList->property("activeFocus").toBool());
        snap(window, "snooze");
        const QDateTime before = store.currentTime();
        QTest::keyClick(window, Qt::Key_3);
        QTRY_VERIFY(!snoozeMenu->property("visible").toBool());
        const QDateTime until = store.task(id)->snoozedUntil;
        QVERIFY(until >= before.addSecs(3600) && until <= store.currentTime().addSecs(3600));
        // Snoozed, it can be woken: the last row, reached with the arrows.
        QTest::keyClick(window, Qt::Key_Z);
        QTRY_VERIFY(snoozeMenu->property("opened").toBool());
        QCOMPARE(snoozeList->property("count").toInt(), 7);
        QTRY_VERIFY(snoozeList->property("activeFocus").toBool());
        for (int i = 0; i < 6; ++i)
            QTest::keyClick(window, i % 2 ? Qt::Key_J : Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!snoozeMenu->property("visible").toBool());
        QVERIFY(!store.task(id)->snoozedUntil.isValid());
        // Escape leaves it alone.
        QTest::keyClick(window, Qt::Key_Z);
        QTRY_VERIFY(snoozeMenu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!snoozeMenu->property("visible").toBool());
        QVERIFY(!store.task(id)->snoozedUntil.isValid());

        // A reminder that is pressed brings its task up in the matrix.
        QTest::keyClick(window, Qt::Key_T);
        QCOMPARE(window->property("mode").toInt(), 2);
        emit notifier.chosen(id, "default");
        QCOMPARE(window->property("mode").toInt(), 0);
        QCOMPARE(backend.selectedId(), id);

        // Space completes the task and A puts it away; the footer counts it.
        auto *archive = qobject_cast<ShelfModel *>(backend.archived());
        auto *trash = qobject_cast<ShelfModel *>(backend.trashed());
        QVERIFY(archive && trash);
        QTest::keyClick(window, Qt::Key_C);
        QVERIFY(backend.showCompleted());
        backend.select(id);
        // The import above brought its own archive and trash along, so
        // both are emptied first and counted from nothing.
        for (const ArchivedTask &archived : QList<ArchivedTask>(store.archived()))
            store.deleteArchived(archived.task.id);
        store.emptyTrash();
        QCOMPARE(archive->count() + trash->count(), 0);
        // The task may have been completed earlier on: it starts out to do.
        if (store.task(id)->completed)
            backend.toggleCompleted(id);
        QTest::keyClick(window, Qt::Key_A);
        QCOMPARE(archive->count(), 0); // still to do: it stays
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_A);
        QCOMPARE(archive->count(), 1);
        // It may repeat, and then completing it added the next one, so the
        // task itself is looked for rather than counted.
        QVERIFY(!store.task(id).has_value());
        QVERIFY(item(window->contentItem(), "view1"));
        QCOMPARE(item(window->contentItem(), "view1")->property("text").toString(), QString("Archive 1"));

        // Shift+A shows the archive. There the matrix's keys are not heard,
        // R brings the task back, and Escape returns to the matrix.
        QTest::keyClick(window, Qt::Key_A, Qt::ShiftModifier);
        QCOMPARE(window->property("mode").toInt(), 1);
        auto *archivePane = item(window->contentItem(), "archive");
        QVERIFY(archivePane);
        QVERIFY(item(archivePane, "list"));
        QCOMPARE(item(archivePane, "list")->property("count").toInt(), 1);
        // The rows are made once the list is laid out.
        QTRY_VERIFY(item(archivePane, "when"));
        QVERIFY(item(archivePane, "when")->property("text").toString().startsWith("Archived "));
        QTest::keyClick(window, Qt::Key_Space);
        QTest::keyClick(window, Qt::Key_1);
        QCOMPARE(archive->count(), 1);
        QTest::keyClick(window, Qt::Key_R);
        QCOMPARE(archive->count(), 0);
        QVERIFY(store.task(id).has_value() && store.task(id)->completed);
        QVERIFY(item(archivePane, "empty"));
        QVERIFY(item(archivePane, "empty")->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(window->property("mode").toInt(), 0);

        // Delete sends it to the trash, and T shows that. Deleting it there
        // is for good, so it asks, and Escape answers no.
        backend.select(id);
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(trash->count(), 1);
        QTest::keyClick(window, Qt::Key_T);
        QCOMPARE(window->property("mode").toInt(), 2);
        auto *trashPane = item(window->contentItem(), "trash");
        QVERIFY(trashPane);
        QTRY_VERIFY(item(trashPane, "when"));
        QCOMPARE(item(trashPane, "when")->property("text").toString(), QString("30 days left"));
        auto *confirmDialog = window->findChild<QObject *>("confirm");
        QVERIFY(confirmDialog);
        auto *confirmQuestion = confirmDialog->findChild<QObject *>("confirmQuestion");
        auto *confirmCancel = confirmDialog->findChild<QObject *>("confirmCancel");
        QVERIFY(confirmQuestion && confirmCancel);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        QVERIFY(confirmQuestion->property("text").toString().contains("Ship the deck"));
        QTRY_VERIFY(confirmCancel->property("activeFocus").toBool());
        snap(window, "trash-confirm");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QCOMPARE(trash->count(), 1);
        QCOMPARE(window->property("mode").toInt(), 2);
        // Asked again and told yes, it is gone, and undo cannot bring it back.
        QTest::keyClick(window, Qt::Key_D);
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmDialog->findChild<QObject *>("confirmGo"), "clicked"));
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QCOMPARE(trash->count(), 0);
        QVERIFY(!store.task(id).has_value());
        QVERIFY(item(trashPane, "empty"));
        QVERIFY(item(trashPane, "empty")->property("visible").toBool());
        // N goes back to the matrix to capture.
        QTest::keyClick(window, Qt::Key_N);
        QCOMPARE(window->property("mode").toInt(), 0);
        QTRY_VERIFY(capture->property("activeFocus").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!capture->property("activeFocus").toBool());

        // Ctrl+, opens how reminders are set. Each choice there takes
        // effect as it is made.
        auto *settings = window->findChild<QObject *>("settings");
        QVERIFY(settings);
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settings->property("opened").toBool());
        auto *settingsContent = qvariant_cast<QQuickItem *>(settings->property("contentItem"));
        QVERIFY(settingsContent);
        auto *remindersBox = item(settingsContent, "settingsReminders");
        auto *closedBox = item(settingsContent, "settingsClosed");
        auto *quietBox = item(settingsContent, "settingsQuiet");
        auto *quietFrom = item(settingsContent, "settingsQuietFrom");
        auto *quietHint = item(settingsContent, "settingsQuietHint");
        QVERIFY(remindersBox && closedBox && quietBox && quietFrom && quietHint);
        QTRY_VERIFY(remindersBox->property("activeFocus").toBool());
        QVERIFY(remindersBox->property("checked").toBool());
        QVERIFY(closedBox->property("visible").toBool() && closedBox->property("checked").toBool());
        snap(window, "reminder-settings");
        // Space on the first box turns reminders off, and the one about
        // the closed app has nothing left to say.
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(!backend.remindersOn());
        QVERIFY(!closedBox->property("enabled").toBool());
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(backend.remindersOn());
        // A default is picked by its chip.
        QTRY_VERIFY(item(settingsContent, "default-15") && item(settingsContent, "default-60"));
        QVERIFY(item(settingsContent, "default-15")->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(settingsContent, "default-60"), "clicked"));
        QCOMPARE(backend.defaultReminder(), 60);
        QVERIFY(item(settingsContent, "default-60")->property("on").toBool());
        // Quiet hours start out as the usual night, and are kept once on.
        QVERIFY(!quietBox->property("checked").toBool() && !quietFrom->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(quietBox, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(quietBox, "toggled"));
        QCOMPARE(backend.quietStart(), QString("22:00"));
        QCOMPARE(backend.quietEnd(), QString("07:00"));
        QVERIFY(quietHint->property("text").toString().startsWith("A reminder that falls between"));
        // A time that does not read is said, and the last good one stays.
        QVERIFY(QMetaObject::invokeMethod(quietFrom, "forceActiveFocus"));
        QVERIFY(QMetaObject::invokeMethod(quietFrom, "selectAll"));
        type(window, "9pm");
        QVERIFY(quietHint->property("text").toString().contains("24-hour clock"));
        QCOMPARE(backend.quietStart(), QString("22:00"));
        QVERIFY(QMetaObject::invokeMethod(quietFrom, "selectAll"));
        type(window, "21:15");
        QCOMPARE(backend.quietStart(), QString("21:15"));
        snap(window, "reminder-settings-quiet");
        // Archiving by itself is a box and three chips for the days.
        auto *archiveBox = item(settingsContent, "settingsArchive");
        QVERIFY(archiveBox);
        QVERIFY(!archiveBox->property("checked").toBool());
        QTRY_VERIFY(item(settingsContent, "archive-30") && item(settingsContent, "archive-90"));
        QVERIFY(item(settingsContent, "archive-30")->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(settingsContent, "archive-90"), "clicked"));
        QCOMPARE(backend.archiveAfterDays(), 90);
        QVERIFY(QMetaObject::invokeMethod(archiveBox, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(archiveBox, "toggled"));
        QVERIFY(backend.autoArchive());
        // The archive says so where its tasks are kept.
        QVERIFY(window->findChild<QObject *>("archive"));
        QCOMPARE(window->findChild<QObject *>("archive")->property("hint").toString(),
                 QString("Completed tasks come here by themselves after 90 days"));
        QVERIFY(QMetaObject::invokeMethod(archiveBox, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(archiveBox, "toggled"));
        QVERIFY(!backend.autoArchive());
        // In a window too low for it, it keeps inside and scrolls, and the
        // view follows the keyboard down to the last button.
        const QSize roomy = window->size();
        window->resize(roomy.width(), 420);
        QTRY_VERIFY(settings->property("height").toReal() <= 420 - 48);
        QCOMPARE(settingsContent->property("contentY").toReal(), 0.0);
        QVERIFY(settingsContent->property("contentHeight").toReal() > settingsContent->height());
        QVERIFY(QMetaObject::invokeMethod(item(settingsContent, "settingsDone"), "forceActiveFocus"));
        QTRY_VERIFY(settingsContent->property("contentY").toReal() > 0.0);
        QVERIFY(QMetaObject::invokeMethod(remindersBox, "forceActiveFocus"));
        QTRY_COMPARE(settingsContent->property("contentY").toReal(), 0.0);
        window->resize(roomy);
        QTRY_VERIFY(settingsContent->property("contentHeight").toReal() <= settingsContent->height() + 1);
        // Ctrl+, closes it as it opened it; open again, it shows what is set.
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(!settings->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settings->property("opened").toBool());
        QVERIFY(quietBox->property("checked").toBool());
        QCOMPARE(quietFrom->property("text").toString(), QString("21:15"));
        QVERIFY(QMetaObject::invokeMethod(quietBox, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(quietBox, "toggled"));
        QCOMPARE(backend.quietStart(), QString());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settings->property("visible").toBool());

        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        // The key that opens a popup closes it too: ? for this one, and
        // Ctrl+K for the palette.
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, '?');
        QTRY_VERIFY(!help->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(!palette->property("visible").toBool());

        // A blocker is picked in the editor by typing some of its title:
        // Enter adds the one that is marked, and Delete on it takes it off.
        QCOMPARE(backend.capture("Order the zinc brackets"), QString());
        const QString brackets = backend.selectedId();
        QCOMPARE(backend.capture("Mount the zinc shelf"), QString());
        const QString shelf = backend.selectedId();
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *blockerField = editor->findChild<QObject *>("editorBlocker");
        QVERIFY(blockerField);
        QVERIFY(QMetaObject::invokeMethod(blockerField, "forceActiveFocus"));
        QTRY_VERIFY(blockerField->property("activeFocus").toBool());
        const qreal bare = form->property("contentHeight").toReal();
        type(window, "zinc");
        QTRY_VERIFY(item(form, "blockerChoice-0"));
        QVERIFY(!item(form, "blockerChoice-1"));
        QVERIFY(item(form, "blockerChoice-0")->property("highlighted").toBool());
        // What is found shows without scrolling for it.
        auto inView = [&](QQuickItem *row) {
            if (!row)
                return false;
            const qreal top = row->mapToItem(form, QPointF(0, 0)).y();
            return top >= 0 && top + row->height() <= form->height() + 0.5;
        };
        QTRY_VERIFY(inView(item(form, "blockerChoice-0")));
        snap(window, "editor-blocker-choices");
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(blockerField->property("text").toString(), QString());
        QTRY_VERIFY(item(form, "blocker-0"));
        QCOMPARE(item(form, "blocker-0")->property("text").toString(), QString("Order the zinc brackets"));
        QVERIFY(editor->property("opened").toBool());
        // Delete on the blocker takes it off and hands the keyboard on.
        // Each step waits for the form to be laid out, as hands would.
        QTRY_VERIFY(inView(item(form, "blocker-0")));
        QVERIFY(QMetaObject::invokeMethod(item(form, "blocker-0"), "forceActiveFocus"));
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(!item(form, "blocker-0"));
        QTRY_VERIFY(blockerField->property("activeFocus").toBool());
        QTRY_COMPARE(form->property("contentHeight").toReal(), bare);
        type(window, "brack");
        QTRY_VERIFY(item(form, "blockerChoice-0"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(item(form, "blocker-0"));
        // The field stays in view as the list above it grows.
        QTRY_VERIFY(inView(qobject_cast<QQuickItem *>(blockerField)));
        snap(window, "editor-blocker");
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(store.task(shelf)->dependencies, QStringList{brackets});
        // Each row says its side of it.
        auto *listed = qobject_cast<TaskListModel *>(backend.quadrants().at(static_cast<int>(store.task(shelf)->quadrant())));
        QVERIFY(listed);
        QCOMPARE(listed->data(listed->index(listed->indexOf(shelf)), TaskListModel::BlockedByRole).toInt(), 1);
        QCOMPARE(listed->data(listed->index(listed->indexOf(brackets)), TaskListModel::BlockingRole).toInt(), 1);
        snap(window, "matrix-blocked");
        // The other way round would close a circle: shown, and not picked.
        backend.select(brackets);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        QVERIFY(editor->findChild<QObject *>("editorBlocking"));
        QCOMPARE(editor->findChild<QObject *>("editorBlocking")->property("text").toString(),
                 QString("Blocking: Mount the zinc shelf"));
        QVERIFY(QMetaObject::invokeMethod(blockerField, "forceActiveFocus"));
        type(window, "shelf");
        QTRY_VERIFY(item(form, "blockerChoice-0"));
        QVERIFY(!item(form, "blockerChoice-0")->property("enabled").toBool());
        snap(window, "editor-blocker-cycle");
        QTest::keyClick(window, Qt::Key_Return);
        QVERIFY(!item(form, "blocker-0"));
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QVERIFY(store.task(brackets)->dependencies.isEmpty());

        // S starts the selected task's timer, and its row counts up; S
        // again stops it.
        QCOMPARE(backend.selectedId(), brackets);
        std::function<void(QQuickItem *, const QString &, QList<QQuickItem *> &)> named =
            [&](QQuickItem *from, const QString &name, QList<QQuickItem *> &found) {
                for (auto *child : from->childItems()) {
                    if (child->objectName() == name && child->isVisible())
                        found << child;
                    named(child, name, found);
                }
            };
        auto timers = [&] {
            QList<QQuickItem *> found;
            named(window->contentItem(), "timer", found);
            return found;
        };
        QVERIFY(timers().isEmpty());
        QTest::keyClick(window, Qt::Key_S);
        QVERIFY(TimeTracking::runningSince(*store.task(brackets)).has_value());
        QTRY_COMPARE(timers().size(), 1);
        QVERIFY2(timers().first()->property("text").toString().startsWith("Timing 0:00"),
                 qPrintable(timers().first()->property("text").toString()));
        snap(window, "matrix-timing");
        QTest::keyClick(window, Qt::Key_S);
        QVERIFY(!TimeTracking::runningSince(*store.task(brackets)).has_value());
        QTRY_VERIFY(timers().isEmpty());
        // The editor takes an estimate, and says what it comes to beside
        // the time tracked so far.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *estimate = editor->findChild<QObject *>("editorEstimate");
        auto *trackedLabel = editor->findChild<QObject *>("editorTracked");
        QVERIFY(estimate && trackedLabel);
        QCOMPARE(trackedLabel->property("text").toString(), QString("Tracked < 1m"));
        QVERIFY(QMetaObject::invokeMethod(estimate, "forceActiveFocus"));
        type(window, "90");
        QCOMPARE(trackedLabel->property("text").toString(), QString("Tracked < 1m of 1h 30m"));
        snap(window, "editor-estimate");
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        QCOMPARE(store.task(brackets)->estimatedMinutes, std::optional<int>(90));

        // V lists the smart views, each with its count. J and K move along
        // them, and P pins the one the keyboard is on: it goes first, and
        // the keyboard with it.
        auto *views = window->findChild<QObject *>("views");
        auto *viewList = window->findChild<QObject *>("viewList");
        auto *viewEditor = window->findChild<QObject *>("viewEditor");
        auto *viewPane = item(window->contentItem(), "viewPane");
        QVERIFY(views && viewList && viewEditor && viewPane);
        // The nine that are always there, and what a backup brought earlier.
        const int had = static_cast<int>(store.customViews().size());
        QTest::keyClick(window, Qt::Key_V);
        QTRY_VERIFY(views->property("opened").toBool());
        QTRY_VERIFY(viewList->property("activeFocus").toBool());
        QCOMPARE(viewList->property("count").toInt(), 9 + had);
        QCOMPARE(viewList->property("currentIndex").toInt(), 0);
        snap(window, "views");
        QTest::keyClick(window, Qt::Key_J);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_J);
        QTest::keyClick(window, Qt::Key_K);
        QCOMPARE(viewList->property("currentIndex").toInt(), 2);
        QTest::keyClick(window, Qt::Key_P);
        QCOMPARE(store.pinnedViews(), QStringList{"overdue"});
        QCOMPARE(viewList->property("currentIndex").toInt(), 0);
        // E and D are for a view of one's own, and do nothing here.
        QTest::keyClick(window, Qt::Key_E);
        QTest::keyClick(window, Qt::Key_D);
        QVERIFY(views->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_P);
        QVERIFY(store.pinnedViews().isEmpty());
        QCOMPARE(viewList->property("currentIndex").toInt(), 2);

        // Return opens the view: one list, with the task keys of the matrix.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!views->property("visible").toBool());
        QCOMPARE(backend.viewId(), QString("overdue"));
        QCOMPARE(window->property("mode").toInt(), 3);
        QVERIFY(item(viewPane, "list") && qobject_cast<TaskListModel *>(backend.viewTasks()));
        QCOMPARE(item(viewPane, "list")->property("count").toInt(),
                 qobject_cast<TaskListModel *>(backend.viewTasks())->count());
        snap(window, "view-overdue");
        // Escape is back in the matrix, and the view is closed.
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(window->property("mode").toInt(), 0);
        QCOMPARE(backend.viewId(), QString());

        // N in the list makes a view. It needs a name; chips say what it
        // asks, and Return in a field saves it and opens it.
        // A task for it to show: urgent and important, with no due date.
        QCOMPARE(backend.capture("Pick a venue !!"), QString());
        QTest::keyClick(window, Qt::Key_V);
        QTRY_VERIFY(views->property("opened").toBool());
        QTRY_VERIFY(viewList->property("activeFocus").toBool());
        QTest::keyClick(window, Qt::Key_N);
        QTRY_VERIFY(viewEditor->property("opened").toBool());
        auto *viewName = viewEditor->findChild<QObject *>("viewName");
        auto *viewProblem = viewEditor->findChild<QObject *>("viewProblem");
        auto *viewContent = viewEditor->property("contentItem").value<QQuickItem *>();
        QVERIFY(viewName && viewProblem && viewContent);
        QTRY_VERIFY(viewName->property("activeFocus").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(viewProblem->property("text").toString(), QString("A view needs a name"));
        QVERIFY(viewEditor->property("opened").toBool());
        // A letter is text here and no shortcut.
        type(window, "Still to do");
        QTRY_VERIFY(item(viewContent, "viewStatus-all") && item(viewContent, "viewStatus-active"));
        QVERIFY(item(viewContent, "viewStatus-all")->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(viewContent, "viewStatus-active"), "clicked"));
        QVERIFY(item(viewContent, "viewStatus-active")->property("on").toBool());
        QVERIFY(item(viewContent, "viewQuadrant-0") && item(viewContent, "viewQuadrant-3"));
        QVERIFY(QMetaObject::invokeMethod(item(viewContent, "viewQuadrant-0"), "clicked"));
        QVERIFY(QMetaObject::invokeMethod(item(viewContent, "viewQuadrant-3"), "clicked"));
        QVERIFY(QMetaObject::invokeMethod(item(viewContent, "viewQuadrant-3"), "clicked"));
        QVERIFY(item(viewContent, "viewQuadrant-0")->property("on").toBool());
        QVERIFY(!item(viewContent, "viewQuadrant-3")->property("on").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(viewContent, "viewFlag-noDueDate"), "clicked"));
        auto *viewDueFrom = viewEditor->findChild<QObject *>("viewDueFrom");
        auto *viewDueUntil = viewEditor->findChild<QObject *>("viewDueUntil");
        auto *viewDueHint = viewEditor->findChild<QObject *>("viewDueHint");
        QVERIFY(viewDueFrom && viewDueUntil && viewDueHint);
        viewDueFrom->setProperty("text", "2026-12-30");
        viewDueUntil->setProperty("text", "2026-12-01");
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(viewProblem->property("text").toString(), QString("The start date must not be after the end date"));
        QVERIFY(viewEditor->property("opened").toBool());
        viewDueFrom->setProperty("text", "");
        viewDueUntil->setProperty("text", "");
        snap(window, "view-editor");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!viewEditor->property("visible").toBool());
        QCOMPARE(store.customViews().size(), had + 1);
        const SmartView mine = store.customViews().last();
        QCOMPARE(mine.name, QString("Still to do"));
        QCOMPARE(mine.criteria.quadrants, QStringList{"urgent-important"});
        QCOMPARE(mine.criteria.status, FilterCriteria::Status::Active);
        QVERIFY(mine.criteria.noDueDate);
        QCOMPARE(backend.viewId(), mine.id);
        QCOMPARE(window->property("mode").toInt(), 3);
        QVERIFY(item(viewPane, "list") && qobject_cast<TaskListModel *>(backend.viewTasks()));
        QCOMPARE(item(viewPane, "list")->property("count").toInt(),
                 qobject_cast<TaskListModel *>(backend.viewTasks())->count());
        const int shown = item(viewPane, "list")->property("count").toInt();
        QVERIFY(shown > 0);
        snap(window, "view-list");

        // In the view Space completes the selected task, which then leaves
        // a list of what is still to do; Ctrl+Z brings it back.
        const QString first = backend.selectedId();
        QVERIFY(!first.isEmpty());
        QTest::keyClick(window, Qt::Key_Space);
        QVERIFY(store.task(first)->completed);
        QCOMPARE(item(viewPane, "list")->property("count").toInt(), shown - 1);
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!store.task(first)->completed);
        QCOMPARE(item(viewPane, "list")->property("count").toInt(), shown);

        // The palette finds a view by its name.
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        QTRY_VERIFY(paletteField->property("activeFocus").toBool());
        type(window, "wins");
        QCOMPARE(paletteList->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!palette->property("visible").toBool());
        QTRY_COMPARE(backend.viewId(), QString("weeks-wins"));
        QCOMPARE(window->property("mode").toInt(), 3);

        // The user's own view is last in the list. E changes it, with its
        // form filled in; D deletes it, once that is confirmed.
        QTest::keyClick(window, Qt::Key_V);
        QTRY_VERIFY(views->property("opened").toBool());
        QTRY_VERIFY(viewList->property("activeFocus").toBool());
        QCOMPARE(viewList->property("count").toInt(), 10 + had);
        // It opens on the view that is showing.
        QCOMPARE(viewList->property("currentIndex").toInt(), 5);
        // J stops at the last one.
        for (int i = 0; i < 12; ++i)
            QTest::keyClick(window, Qt::Key_J);
        QCOMPARE(viewList->property("currentIndex").toInt(), 9 + had);
        QTest::keyClick(window, Qt::Key_E);
        QTRY_VERIFY(viewEditor->property("opened").toBool());
        QCOMPARE(viewName->property("text").toString(), QString("Still to do"));
        QVERIFY(item(viewContent, "viewStatus-active") && item(viewContent, "viewFlag-noDueDate"));
        QVERIFY(item(viewContent, "viewStatus-active")->property("on").toBool());
        QVERIFY(item(viewContent, "viewFlag-noDueDate")->property("on").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!viewEditor->property("visible").toBool());
        QCOMPARE(store.customViews().last().updatedAt, mine.updatedAt);

        QTest::keyClick(window, Qt::Key_V);
        QTRY_VERIFY(views->property("opened").toBool());
        QTRY_VERIFY(viewList->property("activeFocus").toBool());
        for (int i = 0; i < 12; ++i)
            QTest::keyClick(window, Qt::Key_J);
        QTest::keyClick(window, Qt::Key_D);
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        QVERIFY(confirmQuestion->property("text").toString().contains("Still to do"));
        QTRY_VERIFY(confirmCancel->property("activeFocus").toBool());
        // Escape keeps it.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QCOMPARE(store.customViews().size(), had + 1);
        QTest::keyClick(window, Qt::Key_V);
        QTRY_VERIFY(views->property("opened").toBool());
        QTRY_VERIFY(viewList->property("activeFocus").toBool());
        for (int i = 0; i < 12; ++i)
            QTest::keyClick(window, Qt::Key_J);
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmDialog->findChild<QObject *>("confirmGo"), "clicked"));
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QCOMPARE(store.customViews().size(), had);
        QTest::keyClick(window, Qt::Key_M);
        QCOMPARE(window->property("mode").toInt(), 0);

        // The sync. Signed out, the foot of the window says nothing of it,
        // and the palette leads to where to sign in.
        auto *syncWord = window->findChild<QObject *>("syncWord");
        auto *settingsPanel = window->findChild<QObject *>("settings");
        auto *account = window->findChild<QObject *>("account");
        QVERIFY(syncWord && settingsPanel && account);
        QVERIFY(!syncWord->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        QTRY_VERIFY(paletteField->property("activeFocus").toBool());
        type(window, "sign in to sync");
        QCOMPARE(paletteList->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(settingsPanel->property("opened").toBool());
        auto *panel = settingsPanel->property("contentItem").value<QQuickItem *>();
        QVERIFY(panel);
        // Its parts are all there from the start, shown or not.
        for (const char *name : {"signIn-google", "signIn-github", "signInCancel", "signOut", "syncIntro",
                                 "syncProblem", "syncAccount", "syncStatus", "syncNow"})
            QVERIFY2(item(panel, name), name);
        // The dialog opens at its sync section, on the first way to sign in.
        QTRY_VERIFY(item(panel, "signIn-google")->property("activeFocus").toBool());
        QVERIFY(item(panel, "syncIntro")->property("text").toString().startsWith("Sync your tasks with GSD"));
        QVERIFY(!item(panel, "syncAccount")->property("visible").toBool());
        snap(window, "sync-signed-out");
        // Space presses it: the browser is sent off, and the dialog waits.
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_COMPARE(browsed.size(), 1);
        QVERIFY(item(panel, "signInCancel")->property("visible").toBool());
        QVERIFY(!item(panel, "signIn-google")->property("visible").toBool());
        QVERIFY(item(panel, "syncIntro")->property("text").toString().contains("browser"));
        snap(window, "sync-signing-in");
        // Called off, the ways to sign in are back.
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signInCancel"), "clicked"));
        QTRY_VERIFY(item(panel, "signIn-google")->property("visible").toBool());
        // A return the server does not take is said.
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signIn-github"), "clicked"));
        QTRY_VERIFY(item(panel, "syncProblem")->property("visible").toBool());
        QCOMPARE(item(panel, "syncProblem")->property("text").toString(), QString("The sign-in was not completed. Try again."));
        // The browser's return signs in, and the tasks here go up.
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signIn-google"), "clicked"));
        QTRY_COMPARE(browsed.size(), 2);
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QTRY_VERIFY(sync.signedIn());
        QTRY_COMPARE(item(panel, "syncAccount")->property("text").toString(), QString("Signed in as someone@example.com"));
        QVERIFY(!item(panel, "syncProblem")->property("visible").toBool());
        QTRY_VERIFY(item(panel, "syncStatus")->property("text").toString().startsWith("Synced "));
        QTRY_VERIFY(!sync.busy());
        QTRY_COMPARE(item(panel, "syncNow")->property("text").toString(), QString("Sync now"));
        {
            QMutexLocker lock(&pocketbase.mutex);
            QCOMPARE(pocketbase.server.records.size(), store.tasks().size());
        }
        QVERIFY(syncWord->property("visible").toBool());
        QCOMPARE(syncWord->property("text").toString(), QString("Synced"));
        snap(window, "sync-signed-in");
        // A change that cannot be sent is said, here and at the foot.
        Task unsendable = store.tasks().first();
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.failTaskIds << unsendable.id;
        }
        unsendable.title += " (reworded)";
        QVERIFY(store.update(unsendable).has_value());
        QTRY_VERIFY(!store.pendingQueue().isEmpty() && store.pendingQueue().first().retryCount == 1);
        store.bumpQueueRetry(store.pendingQueue().first().id, "HTTP 500", 1, true);
        sync.setActive(true);
        QTRY_COMPARE(item(panel, "syncStatus")->property("text").toString(),
                     QString("1 change could not be sent. Sync now tries it again."));
        sync.setActive(false);
        QCOMPARE(syncWord->property("text").toString(), QString("Sync needs a look"));
        // Per-item failed sync operations row appears in Settings with Retry and Dismiss.
        QVERIFY(item(panel, "failedSyncSection") && item(panel, "failedSyncSection")->property("visible").toBool());
        QVERIFY(item(panel, "failedSyncRetry-0") && item(panel, "failedSyncDismiss-0"));
        // Auto-sync toggle, interval chips, Copy auth token, and Sign out everywhere exist when signed in.
        QVERIFY(item(panel, "settingsAutoSync") && item(panel, "syncInterval-5"));
        QVERIFY(item(panel, "copyAuthTokenButton") && item(panel, "signOutEverywhereButton"));
        QVERIFY(sync.copyAuthToken());
        snap(window, "sync-failed");
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.failTaskIds.clear();
        }
        QTRY_VERIFY(!sync.busy());
        QVERIFY(QMetaObject::invokeMethod(item(panel, "failedSyncRetry-0"), "clicked"));
        QTRY_VERIFY(item(panel, "syncStatus")->property("text").toString().startsWith("Synced "));
        QTRY_VERIFY(!sync.busy());
        QVERIFY(!item(panel, "failedSyncSection")->property("visible").toBool());
        // Sign out everywhere revokes sessions on the server and signs out locally.
        const qsizetype kept = store.tasks().size();
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signOutEverywhereButton"), "clicked"));
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmDialog->findChild<QObject *>("confirmGo"), "clicked"));
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QTRY_VERIFY(!sync.signedIn());
        QTRY_VERIFY(item(panel, "signIn-google")->property("visible").toBool());
        QVERIFY(!syncWord->property("visible").toBool());
        QCOMPARE(store.tasks().size(), kept);

        // Signing in to another account than the tasks were synced with
        // asks first what becomes of them, over the settings.
        store.setSyncOwner("someone-before");
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signIn-google"), "clicked"));
        QTRY_COMPARE(browsed.size(), 3);
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QTRY_VERIFY(account->property("opened").toBool());
        auto *question = account->property("contentItem").value<QQuickItem *>();
        QVERIFY(question);
        QVERIFY(item(question, "accountQuestion") && item(question, "accountCancel") && item(question, "accountKeep"));
        QCOMPARE(item(question, "accountQuestion")->property("text").toString(), QString("Different account"));
        // Cancel has the keyboard, and Escape is Cancel: signed out again,
        // with nothing changed.
        QTRY_VERIFY(item(question, "accountCancel")->property("activeFocus").toBool());
        QCOMPARE(syncWord->property("text").toString(), QString("Signed out"));
        snap(window, "sync-account");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!account->property("visible").toBool());
        QVERIFY(!sync.asking() && !sync.signedIn());
        QCOMPARE(store.tasks().size(), kept);
        QCOMPARE(store.syncOwner(), QString("someone-before"));
        // Asked again, keeping the tasks signs in with them.
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signIn-google"), "clicked"));
        QTRY_COMPARE(browsed.size(), 4);
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        QTRY_VERIFY(account->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(question, "accountKeep"), "clicked"));
        QTRY_VERIFY(!account->property("visible").toBool());
        QVERIFY(sync.signedIn());
        QCOMPARE(store.tasks().size(), kept);
        QTRY_VERIFY(!sync.busy());
        // The palette now offers what fits a sign-in.
        if (settingsPanel->property("opened").toBool())
            QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settingsPanel->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        QCOMPARE(paletteList->property("count").toInt(), 31);
        // Sync history opens from the palette, shows totals and entries,
        // and can be cleared after confirmation.
        type(window, "sync history");
        QCOMPARE(paletteList->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        auto *syncHistory = window->findChild<QObject *>("syncHistory");
        QVERIFY(syncHistory);
        QTRY_VERIFY(syncHistory->property("opened").toBool());
        auto *historyContent = syncHistory->property("contentItem").value<QQuickItem *>();
        QVERIFY(historyContent);
        QVERIFY(item(historyContent, "historyTotal"));
        QVERIFY(item(historyContent, "historyTotal")->property("text").toString().toInt() >= 1);
        QVERIFY(item(historyContent, "syncHistoryList")->property("visible").toBool());
        snap(window, "sync-history");
        QVERIFY(QMetaObject::invokeMethod(item(historyContent, "syncHistoryClear"), "clicked"));
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmDialog->findChild<QObject *>("confirmGo"), "clicked"));
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QTRY_VERIFY(item(historyContent, "syncHistoryEmpty")->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!syncHistory->property("visible").toBool());

        // Account deletion from Settings: Cancel leaves everything alone; a
        // failure surfaces in Settings; confirming deletes the remote account
        // and keeps or erases local data as asked.
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settingsPanel->property("opened").toBool());
        QVERIFY(item(panel, "deleteAccountButton") && item(panel, "syncHistoryButton"));
        QVERIFY(item(panel, "deleteAccountButton")->property("visible").toBool());
        auto *deleteAccount = window->findChild<QObject *>("deleteAccount");
        QVERIFY(deleteAccount);
        QVERIFY(QMetaObject::invokeMethod(item(panel, "deleteAccountButton"), "clicked"));
        QTRY_VERIFY(deleteAccount->property("opened").toBool());
        auto *deleteContent = deleteAccount->property("contentItem").value<QQuickItem *>();
        QVERIFY(deleteContent);
        QTRY_VERIFY(item(deleteContent, "deleteAccountCancel")->property("activeFocus").toBool());
        snap(window, "sync-delete-account");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!deleteAccount->property("visible").toBool());
        QVERIFY(sync.signedIn());

        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.accountRouteDeployed = true;
            pocketbase.server.routeFailureStatus = 500;
        }
        QVERIFY(QMetaObject::invokeMethod(item(panel, "deleteAccountButton"), "clicked"));
        QTRY_VERIFY(deleteAccount->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(deleteContent, "deleteAccountGo"), "clicked"));
        QTRY_VERIFY(!deleteAccount->property("visible").toBool());
        QVERIFY(sync.signedIn());
        QCOMPARE(item(panel, "syncDeletionProblem")->property("text").toString(),
                 QString("Your account could not be deleted right now. Check your connection and try again."));

        // Keep local tasks on deletion.
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.accountRouteDeployed = false;
            pocketbase.server.routeFailureStatus = 0;
        }
        const qsizetype beforeDeleteCount = store.tasks().size();
        QVERIFY(QMetaObject::invokeMethod(item(panel, "deleteAccountButton"), "clicked"));
        QTRY_VERIFY(deleteAccount->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(item(deleteContent, "deleteAccountGo"), "clicked"));
        QTRY_VERIFY(!deleteAccount->property("visible").toBool());
        QVERIFY(!sync.signedIn());
        QCOMPARE(store.tasks().size(), beforeDeleteCount);
        QCOMPARE(notice->property("text").toString(), QString("Account deleted. Your tasks stay on this device."));

        // Re-sign in and erase local data too.
        {
            QMutexLocker lock(&pocketbase.mutex);
            pocketbase.server.accountDeletedOnServer = false;
        }
        QVERIFY(QMetaObject::invokeMethod(item(panel, "signIn-google"), "clicked"));
        QTRY_COMPARE(browsed.size(), 5);
        sync.openUrl(QUrl("gsd://oauth-callback?code=good-code&state=state-1"));
        if (account->property("opened").toBool())
            QVERIFY(QMetaObject::invokeMethod(item(question, "accountKeep"), "clicked"));
        QTRY_VERIFY(sync.signedIn());
        QTRY_VERIFY(!sync.busy());
        QVERIFY(QMetaObject::invokeMethod(item(panel, "deleteAccountButton"), "clicked"));
        QTRY_VERIFY(deleteAccount->property("opened").toBool());
        auto *eraseBox = item(deleteContent, "deleteAccountEraseLocal");
        QVERIFY(eraseBox);
        QVERIFY(QMetaObject::invokeMethod(eraseBox, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(item(deleteContent, "deleteAccountGo"), "clicked"));
        QTRY_VERIFY(!deleteAccount->property("visible").toBool());
        QVERIFY(!sync.signedIn());
        QVERIFY(store.tasks().isEmpty());
        QCOMPARE(notice->property("text").toString(), QString("Account and local data deleted."));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settingsPanel->property("visible").toBool());

        // Saved items, Escalation, Today's top three, Duplicate, Weekly sweep,
        // Dashboard, and standalone Erase local data driven through the window.
        const QString todayIso = backend.duePresets().value(0);
        QCOMPARE(backend.capture("Read architecture RFC * #reading https://example.com/rfc"), QString());
        const QString rfcId = backend.selectedId();
        QTest::keyClick(window, Qt::Key_B);
        QVERIFY(store.task(rfcId)->savedAt.isValid());
        QCOMPARE(item(window->contentItem(), "view4")->property("text").toString(), QString("Saved 1"));
        QTest::keyClick(window, Qt::Key_S, Qt::ShiftModifier);
        QCOMPARE(window->property("mode").toInt(), 4);
        auto *savedPane = item(window->contentItem(), "saved");
        QVERIFY(savedPane);
        QTRY_COMPARE(item(savedPane, "list")->property("count").toInt(), 1);
        snap(window, "saved");
        // Return edits notes; R opens Return to matrix.
        auto *savedNotesDialog = window->findChild<QObject *>("savedNotesDialog");
        auto *savedReturnDialog = window->findChild<QObject *>("savedReturnDialog");
        QVERIFY(savedNotesDialog && savedReturnDialog);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(savedNotesDialog->property("opened").toBool());
        auto *savedNotesField = savedNotesDialog->findChild<QObject *>("savedNotesField");
        QVERIFY(savedNotesField);
        savedNotesField->setProperty("text", "Read before Q4 planning\nhttps://example.com/rfc");
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!savedNotesDialog->property("visible").toBool());
        QVERIFY(store.task(rfcId)->description.contains("Q4 planning"));
        QTest::keyClick(window, Qt::Key_R);
        QTRY_VERIFY(savedReturnDialog->property("opened").toBool());
        auto *returnContent = savedReturnDialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(returnContent);
        returnContent->findChild<QObject *>("savedReturnDate")->setProperty("text", todayIso);
        QVERIFY(QMetaObject::invokeMethod(item(returnContent, "savedReturnSave"), "clicked"));
        QTRY_VERIFY(!savedReturnDialog->property("visible").toBool());
        QVERIFY(!store.task(rfcId)->savedAt.isValid());
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(window->property("mode").toInt(), 0);

        // Escalation & Mark urgent (U), Today's top three (F), and Duplicate (Ctrl+D).
        backend.select(rfcId);
        QVERIFY(!store.task(rfcId)->urgent);
        QTest::keyClick(window, Qt::Key_U);
        QVERIFY(store.task(rfcId)->urgent);
        QCOMPARE(store.task(rfcId)->quadrant(), Quadrant::DoFirst);
        QTest::keyClick(window, Qt::Key_F);
        QCOMPARE(backend.todayPicks().size(), 1);
        auto *todayStrip = item(window->contentItem(), "todayStrip");
        QVERIFY(todayStrip && todayStrip->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(store.tasks().size(), 2);
        const QString dupId = backend.selectedId();
        QVERIFY(dupId != rfcId);
        QCOMPARE(saveWith(backend, dupId, {{"dueDate", "2020-01-01"}}), QString());
        QVERIFY(QMetaObject::invokeMethod(item(todayStrip, "todayPickToggle"), "clicked"));
        snap(window, "today-strip");

        // Weekly sweep (W) and Review dashboard (G).
        auto *sweepDialog = window->findChild<QObject *>("sweepDialog");
        auto *dashboardDialog = window->findChild<QObject *>("dashboardDialog");
        QVERIFY(sweepDialog && dashboardDialog);
        QTest::keyClick(window, Qt::Key_W);
        QTRY_VERIFY(sweepDialog->property("opened").toBool());
        auto *sweepContent = sweepDialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(sweepContent && item(sweepContent, "sweepTitle"));
        snap(window, "weekly-sweep");
        QVERIFY(QMetaObject::invokeMethod(item(sweepContent, "sweepCompleteBtn"), "clicked"));
        if (!backend.sweepCard().value("finished").toBool())
            QVERIFY(QMetaObject::invokeMethod(item(sweepContent, "sweepDoneBtn"), "clicked"));
        else
            QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!sweepDialog->property("visible").toBool());

        QTest::keyClick(window, Qt::Key_G);
        QTRY_VERIFY(dashboardDialog->property("opened").toBool());
        auto *dashContent = dashboardDialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(dashContent);
        QTRY_COMPARE(item(dashContent, "dashActive")->property("text").toString(), QString("1"));
        QCOMPARE(item(dashContent, "dashCompleted")->property("text").toString(), QString("1"));
        QVERIFY(item(dashContent, "dashboardVerdictLead"));
        QCOMPARE(item(dashContent, "dashboardVerdictLead")->property("text").toString(),
                 QString("You completed 1 task this week."));
        QVERIFY(item(dashContent, "dashStreak") && item(dashContent, "dashboardPrompts"));
        QCOMPARE(item(dashContent, "dashStreak")->property("text").toString(), QString("1 day"));
        QVERIFY(dashboardDialog->findChild<QObject *>("dashboardSweepBtn"));
        snap(window, "dashboard");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!dashboardDialog->property("visible").toBool());

        // Erase local data from Settings while signed out (verifying storage breakdown & export gate).
        QTest::keyClick(window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_VERIFY(settingsPanel->property("opened").toBool());
        QVERIFY(item(panel, "storageSummaryTotal") && item(panel, "storageSummaryBreakdown"));
        QVERIFY(item(panel, "settingsSweepReminder"));
        QVERIFY(item(panel, "eraseLocalDataButton"));
        QVERIFY(QMetaObject::invokeMethod(item(panel, "eraseLocalDataButton"), "clicked"));
        QTRY_VERIFY(confirmDialog->property("opened").toBool());
        auto *confirmExportFirst = confirmDialog->findChild<QObject *>("confirmExportFirst");
        auto *confirmGoBtn = confirmDialog->findChild<QObject *>("confirmGo");
        QVERIFY(confirmExportFirst && confirmGoBtn);
        QVERIFY(confirmGoBtn->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(confirmExportFirst, "toggle"));
        QVERIFY(QMetaObject::invokeMethod(confirmExportFirst, "toggled"));
        QVERIFY(!confirmGoBtn->property("enabled").toBool());
        QTemporaryDir exportDir;
        picker.answer = QUrl::fromLocalFile(exportDir.filePath("pre-erase.json"));
        QVERIFY(QMetaObject::invokeMethod(confirmDialog->findChild<QObject *>("confirmExportNow"), "clicked"));
        QTRY_VERIFY(confirmGoBtn->property("enabled").toBool());
        QVERIFY(QFileInfo::exists(exportDir.filePath("pre-erase.json")));
        QVERIFY(QMetaObject::invokeMethod(confirmGoBtn, "clicked"));
        QTRY_VERIFY(!confirmDialog->property("visible").toBool());
        QVERIFY(store.tasks().isEmpty());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settingsPanel->property("visible").toBool());

        // Web task-level parity: capture override pill + Add button, quadrant "+"
        // full new-task composer, inline row actions & overflow menu, task detail
        // sheet with subtask checkboxes, share dialog, smart view strip, cross-quadrant
        // drag-and-drop, editor delete, and footer Undo chip.
        auto *capturePill = item(window->contentItem(), "captureQuadrantPill");
        auto *captureAddBtn = item(window->contentItem(), "captureAddBtn");
        QVERIFY(capturePill && captureAddBtn);
        QCOMPARE(landing->property("text").toString(), QString("Auto"));
        const QPointF pillCenter = capturePill->mapToScene(QPointF(capturePill->width() / 2, capturePill->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, pillCenter.toPoint());
        QCOMPARE(landing->property("text").toString(), QString("Do First"));
        QTest::keyClick(window, Qt::Key_N);
        QTRY_VERIFY(capture->property("activeFocus").toBool());
        type(window, "Pinned override task");
        QVERIFY(QMetaObject::invokeMethod(captureAddBtn, "clicked"));
        QCOMPARE(store.tasks().size(), 1);
        QCOMPARE(store.tasks().first().quadrant(), Quadrant::DoFirst);
        QCOMPARE(landing->property("text").toString(), QString("Auto"));

        // Quadrant "+" opens the full composer pre-set to Schedule (pane1).
        auto *pane1Add = item(schedule, "addInQuadrant");
        QVERIFY(pane1Add);
        const QPointF addCenter = pane1Add->mapToScene(QPointF(pane1Add->width() / 2, pane1Add->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, addCenter.toPoint());
        QTRY_VERIFY(editor->property("opened").toBool());
        QVERIFY(editor->property("creating").toBool());
        QCOMPARE(editor->property("title").toString(), QString("New task"));
        QCOMPARE(button->property("text").toString(), QString("Add task"));
        QVERIFY(editor->findChild<QObject *>("editorDelete"));
        QVERIFY(!editor->findChild<QObject *>("editorDelete")->property("visible").toBool());
        QTRY_VERIFY(title->property("activeFocus").toBool());
        type(window, "Launch desktop parity");
        note->setProperty("text", "Verify every task-level control\nhttps://example.com/spec");
        editor->findChild<QObject *>("editorTags")->setProperty("text", "desktop, parity");
        QVERIFY(QMetaObject::invokeMethod(today, "clicked"));
        subtask->setProperty("text", "Check details sheet");
        snap(window, "new-task-composer");
        QTest::keyClick(window, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY(!editor->property("visible").toBool());
        const QString parityId = backend.selectedId();
        QVERIFY(store.task(parityId).has_value());
        QCOMPARE(store.task(parityId)->quadrant(), Quadrant::Schedule);
        QCOMPARE(store.task(parityId)->subtasks.size(), 1);

        // Selected task reveals inline row actions and opens the overflow menu.
        QTRY_VERIFY(item(schedule, "rowActions") && item(schedule, "rowActions")->property("visible").toBool());
        for (const char *btnName : {"rowInspectBtn", "rowSaveBtn", "rowEditBtn", "rowDeleteBtn", "rowMoreBtn"})
            QVERIFY2(item(schedule, btnName), btnName);
        auto *taskActionMenu = window->findChild<QObject *>("taskActionMenu");
        QVERIFY(taskActionMenu);
        QVERIFY(QMetaObject::invokeMethod(item(schedule, "rowMoreBtn"), "triggered"));
        QTRY_VERIFY(taskActionMenu->property("opened").toBool());
        snap(window, "task-menu");
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!taskActionMenu->property("visible").toBool());

        // I opens the task detail inspector and ticks subtasks in place.
        auto *taskDetailDialog = window->findChild<QObject *>("taskDetailDialog");
        QVERIFY(taskDetailDialog);
        QTest::keyClick(window, Qt::Key_I);
        QTRY_VERIFY(taskDetailDialog->property("opened").toBool());
        auto *detailContent = taskDetailDialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(detailContent);
        QCOMPARE(item(detailContent, "detailTitle")->property("text").toString(), QString("Launch desktop parity"));
        QCOMPARE(item(detailContent, "detailSubtaskSummary")->property("text").toString(), QString("0 of 1 complete"));
        snap(window, "task-details");
        auto *detailSub0 = item(detailContent, "detailSubtask-0");
        QVERIFY(detailSub0);
        QVERIFY(QMetaObject::invokeMethod(detailSub0, "clicked"));
        QVERIFY(store.task(parityId)->subtasks.first().completed);
        QTRY_COMPARE(item(detailContent, "detailSubtaskSummary")->property("text").toString(), QString("1 of 1 complete"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!taskDetailDialog->property("visible").toBool());
        QVERIFY(backend.inspectedId().isEmpty());

        // Ctrl+Shift+C opens the Share dialog, validates recipient email, and copies details.
        auto *shareTaskDialog = window->findChild<QObject *>("shareTaskDialog");
        QVERIFY(shareTaskDialog);
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(shareTaskDialog->property("opened").toBool());
        auto *shareContent = shareTaskDialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(shareContent);
        QVERIFY(item(shareContent, "sharePreview")->property("text").toString().contains("Launch desktop parity"));
        item(shareContent, "shareEmailField")->setProperty("text", "not-an-email");
        QVERIFY(QMetaObject::invokeMethod(item(shareContent, "shareSendEmailBtn"), "clicked"));
        QVERIFY(item(shareContent, "shareEmailProblem")->property("visible").toBool());
        item(shareContent, "shareEmailField")->setProperty("text", "");
        snap(window, "share-task");
        QVERIFY(QMetaObject::invokeMethod(item(shareContent, "shareCopyBtn"), "clicked"));
        QTRY_VERIFY(!shareTaskDialog->property("visible").toBool());
        if (QGuiApplication::clipboard())
            QVERIFY(QGuiApplication::clipboard()->text().contains("Launch desktop parity"));

        // Pinned smart views strip switches between All tasks and pinned views.
        auto *smartViewStrip = item(window->contentItem(), "smartViewStrip");
        QVERIFY(smartViewStrip && !smartViewStrip->property("visible").toBool());
        backend.togglePin("today-focus");
        QTRY_VERIFY(smartViewStrip->property("visible").toBool());
        QVERIFY(item(smartViewStrip, "stripView-today-focus"));
        QVERIFY(QMetaObject::invokeMethod(item(smartViewStrip, "stripView-today-focus"), "clicked"));
        QCOMPARE(window->property("mode").toInt(), 3);
        QVERIFY(QMetaObject::invokeMethod(item(smartViewStrip, "stripAllTasks"), "clicked"));
        QCOMPARE(window->property("mode").toInt(), 0);
        backend.togglePin("today-focus");
        QTRY_VERIFY(!smartViewStrip->property("visible").toBool());

        // Cross-quadrant pointer drag moves parityId from Schedule (pane1) to Delegate (pane2).
        auto *delegatePane = item(window->contentItem(), "pane2");
        auto *dragPreview = item(window->contentItem(), "dragPreview");
        auto *grip = item(schedule, "dragGrip");
        QVERIFY(delegatePane && dragPreview && grip);
        const QPoint gripPt = grip->mapToScene(QPointF(grip->width() / 2, grip->height() / 2)).toPoint();
        const QPoint dropPt = delegatePane->mapToScene(QPointF(delegatePane->width() / 2, 48)).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, gripPt);
        QTest::mouseMove(window, gripPt + QPoint(12, 12));
        QTest::mouseMove(window, dropPt);
        QTRY_VERIFY(dragPreview->property("visible").toBool());
        QVERIFY(delegatePane->property("dropTarget").toBool());
        snap(window, "matrix-drag");
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, dropPt);
        QTRY_VERIFY(!dragPreview->property("visible").toBool());
        QCOMPARE(store.task(parityId)->quadrant(), Quadrant::Delegate);

        // Editor Delete button deletes the task and footer Undo chip restores it.
        backend.select(parityId);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(editor->property("opened").toBool());
        auto *editorDelete = editor->findChild<QObject *>("editorDelete");
        QVERIFY(editorDelete && editorDelete->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(editorDelete, "clicked"));
        QTRY_VERIFY(!editor->property("visible").toBool());
        QVERIFY(!store.task(parityId).has_value());
        auto *noticeUndoBtn = item(window->contentItem(), "noticeUndoBtn");
        QVERIFY(noticeUndoBtn && noticeUndoBtn->property("visible").toBool());
        QVERIFY(QMetaObject::invokeMethod(noticeUndoBtn, "clicked"));
        QVERIFY(store.task(parityId).has_value());

        // Live matrix filter (Ctrl+F), summary caption pills, filtered-empty state,
        // and multi-line paste batch capture in the capture bar.
        auto *matrixSearch = item(window->contentItem(), "matrixSearch");
        auto *matrixCaptionActive = item(window->contentItem(), "matrixCaptionActive");
        auto *matrixFilteredEmpty = item(window->contentItem(), "matrixFilteredEmpty");
        QVERIFY(matrixSearch && matrixCaptionActive && matrixFilteredEmpty);
        QCOMPARE(matrixCaptionActive->property("text").toString(), QString("2 active"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(matrixSearch->property("activeFocus").toBool());
        type(window, "parity");
        QCOMPARE(matrixCaptionActive->property("text").toString(), QString("1 active"));
        QCOMPARE(item(doFirst, "list")->property("count").toInt(), 0);
        QCOMPARE(item(delegatePane, "list")->property("count").toInt(), 1);
        snap(window, "matrix-filtered");
        type(window, "-nomatch");
        QTRY_VERIFY(matrixFilteredEmpty->property("visible").toBool());
        snap(window, "matrix-filtered-empty");
        QVERIFY(QMetaObject::invokeMethod(item(matrixFilteredEmpty, "clearMatrixSearchBtn"), "clicked"));
        QTRY_VERIFY(!matrixFilteredEmpty->property("visible").toBool());
        QCOMPARE(matrixCaptionActive->property("text").toString(), QString("2 active"));

        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setText("Batch line one !!\nBatch line two *");
            QTest::keyClick(window, Qt::Key_N);
            QTRY_VERIFY(capture->property("activeFocus").toBool());
            QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
            QCOMPARE(store.tasks().size(), 4);
            QTest::keyClick(window, Qt::Key_Escape);
        }

        backend.eraseLocalData();
        QVERIFY(store.tasks().isEmpty());

        // The header says whose window this is: the GSD mark and its name,
        // in the brand's pigments for a dark ground while the theme is
        // dark, and drawn, which a file missing from the binary is not.
        auto *brand = item(window->contentItem(), "brand");
        QVERIFY(brand);
        const int ready = 1; // Image.Ready
        QVERIFY(brand->property("visible").toBool());
        QCOMPARE(brand->property("source").toUrl(), QUrl("qrc:/gsd-lockup-dark.svg"));
        QTRY_COMPARE(brand->property("status").toInt(), ready);
        // The name is never smaller than the brand allows, and its shape is kept.
        QCOMPARE(brand->property("height").toInt(), 40);
        QCOMPARE(brand->property("paintedWidth").toInt(), brand->property("width").toInt());
        QVERIFY(qAbs(brand->property("paintedHeight").toDouble() - 40) < 1);
        QCOMPARE(brand->property("x").toInt(), 2);
        QVERIFY(capture->property("x").toInt() >= brand->property("x").toInt() + brand->property("width").toInt() + 18);
        // A narrow window keeps the mark and gives the name's room to the
        // capture bar.
        const int wide = window->width();
        window->setWidth(800);
        QTRY_COMPARE(brand->property("source").toUrl(), QUrl("qrc:/gsd-mark-dark.svg"));
        QTRY_COMPARE(brand->property("status").toInt(), ready);
        QTRY_COMPARE(brand->property("width").toInt(), 32);
        QCOMPARE(brand->property("height").toInt(), 32);
        snap(window, "header-narrow");
        window->setWidth(wide);
        QTRY_COMPARE(brand->property("source").toUrl(), QUrl("qrc:/gsd-lockup-dark.svg"));
        // A light theme brings the pigments for a light ground, at once.
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "background = \"#fafafa\"\nforeground = \"#202020\"\n"));
        QTRY_VERIFY(theme.light());
        QTRY_COMPARE(brand->property("source").toUrl(), QUrl("qrc:/gsd-lockup.svg"));
        QTRY_COMPARE(brand->property("status").toInt(), ready);
        snap(window, "header-light");

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void e2eeCryptoCorpus() {
        const QJsonObject corpus = readCatalog(QFINDTESTDATA("fixtures/cross-platform/e2ee-crypto-corpus.json"));
        QVERIFY(!corpus.isEmpty());

        // 1. encodeLP vector
        const QJsonObject lpVec = corpus.value("encodeLPVector").toObject();
        QStringList fields;
        for (const QJsonValue &v : lpVec.value("fields").toArray())
            fields << v.toString();
        QCOMPARE(E2eeCrypto::encodeBase64Url(E2eeCrypto::encodeLP(fields)), lpVec.value("expectedBase64Url").toString());

        // 2. padding vectors + strict zero trailing byte check
        for (const QJsonValue &val : corpus.value("paddingVectors").toArray()) {
            const QJsonObject pv = val.toObject();
            const int expectedBucket = pv.value("expectedBucketBytes").toInt();
            const QByteArray plain = pv.contains("plaintextUtf8")
                                         ? pv.value("plaintextUtf8").toString().toUtf8()
                                         : QByteArray(pv.value("plaintextBytesLength").toInt(), 'a');
            const QByteArray padded = E2eeCrypto::padPlaintext(plain);
            QCOMPARE(static_cast<int>(padded.size()), expectedBucket);
            if (pv.contains("expectedPaddedBase64Url"))
                QCOMPARE(E2eeCrypto::encodeBase64Url(padded), pv.value("expectedPaddedBase64Url").toString());
            QCOMPARE(E2eeCrypto::unpadPlaintext(padded), plain);
            if (padded.size() > 4 + plain.size()) {
                QByteArray mutated = padded;
                mutated[mutated.size() - 1] = 1;
                QVERIFY_THROWS_EXCEPTION(E2eeDecryptError, E2eeCrypto::unpadPlaintext(mutated));
            }
        }

        // 3. recovery key vector + aliases + invalid cases
        const QJsonObject rkVec = corpus.value("recoveryKeyVector").toObject();
        const QByteArray rawRec = E2eeCrypto::decodeBase64Url(rkVec.value("rawKeyBase64Url").toString());
        const QString formattedRec = rkVec.value("formatted").toString();
        QCOMPARE(E2eeCrypto::formatRecoveryKey(rawRec), formattedRec);
        QCOMPARE(E2eeCrypto::parseRecoveryKey(formattedRec), rawRec);
        for (const QJsonValue &alias : rkVec.value("normalizedAliases").toArray())
            QCOMPARE(E2eeCrypto::parseRecoveryKey(alias.toString()), rawRec);
        for (const QJsonValue &bad : rkVec.value("invalidCases").toArray())
            QVERIFY_THROWS_EXCEPTION(E2eeInvalidRecoveryKeyError, E2eeCrypto::parseRecoveryKey(bad.toString()));

        // 4. vault vector: NFC/NFD PBKDF2, recovery KEK, wrap/unwrap, AAD tamper, all 4 vaultAuthProofs
        const QJsonObject vv = corpus.value("vaultVector").toObject();
        const QString userId = vv.value("userId").toString();
        const QString vaultUuid = vv.value("vaultUuid").toString();
        const QByteArray dek1 = E2eeCrypto::decodeBase64Url(vv.value("dek1Base64Url").toString());
        const QByteArray dek2 = E2eeCrypto::decodeBase64Url(vv.value("dek2Base64Url").toString());
        const QString kdf = vv.value("kdf").toString();
        const int iterations = vv.value("iterations").toInt();
        const QString kdfSaltB64 = vv.value("kdfSaltBase64Url").toString();
        const QString recSaltB64 = vv.value("recoverySaltBase64Url").toString();
        const QByteArray kdfSalt = E2eeCrypto::decodeBase64Url(kdfSaltB64);
        const QByteArray recSalt = E2eeCrypto::decodeBase64Url(recSaltB64);
        const QByteArray authSalt1 = E2eeCrypto::decodeBase64Url(vv.value("vaultAuthSalt1Base64Url").toString());
        const QByteArray authSalt2 = E2eeCrypto::decodeBase64Url(vv.value("vaultAuthSalt2Base64Url").toString());

        const QByteArray kekNfc = E2eeCrypto::derivePassphraseKek(vv.value("passphraseNfc").toString(), kdfSalt, iterations);
        const QByteArray kekNfd = E2eeCrypto::derivePassphraseKek(vv.value("passphraseNfd").toString(), kdfSalt, iterations);
        QCOMPARE(E2eeCrypto::encodeBase64Url(kekNfc), vv.value("expectedPassphraseKekBase64Url").toString());
        QCOMPARE(kekNfd, kekNfc);

        const QByteArray recKek = E2eeCrypto::deriveRecoveryKek(rawRec, recSalt, userId, vaultUuid);
        QCOMPARE(E2eeCrypto::encodeBase64Url(recKek), vv.value("expectedRecoveryKekBase64Url").toString());

        const QByteArray passAad = E2eeCrypto::buildPassphraseWrapAad(userId, vaultUuid, 1, 1, kdf, iterations, kdfSaltB64);
        const QByteArray recAad = E2eeCrypto::buildRecoveryWrapAad(userId, vaultUuid, 1, 1, recSaltB64);
        QCOMPARE(E2eeCrypto::encodeBase64Url(passAad), vv.value("expectedPassphraseWrapAadBase64Url").toString());
        QCOMPARE(E2eeCrypto::encodeBase64Url(recAad), vv.value("expectedRecoveryWrapAadBase64Url").toString());

        const QByteArray ivPass = E2eeCrypto::decodeBase64Url(vv.value("wrapIvPassphraseBase64Url").toString());
        const QByteArray ivRec = E2eeCrypto::decodeBase64Url(vv.value("wrapIvRecoveryBase64Url").toString());
        const QString wrappedPass = E2eeCrypto::wrapDek(dek1, kekNfc, passAad, ivPass);
        const QString wrappedRec = E2eeCrypto::wrapDek(dek1, recKek, recAad, ivRec);
        QCOMPARE(wrappedPass, vv.value("expectedWrappedDekPassphrase").toString());
        QCOMPARE(wrappedRec, vv.value("expectedWrappedDekRecovery").toString());
        QCOMPARE(E2eeCrypto::unwrapDek(wrappedPass, kekNfc, passAad), dek1);
        QCOMPARE(E2eeCrypto::unwrapDek(wrappedRec, recKek, recAad), dek1);

        const QByteArray badAad = E2eeCrypto::buildPassphraseWrapAad(userId, vaultUuid, 2, 1, kdf, iterations, kdfSaltB64);
        QVERIFY_THROWS_EXCEPTION(E2eeDecryptError, E2eeCrypto::unwrapDek(wrappedPass, kekNfc, badAad));

        const QJsonObject proofs = vv.value("vaultAuthProofs").toObject();
        const auto p11 = E2eeCrypto::deriveVaultAuthProof(dek1, authSalt1, userId, vaultUuid, 1, 1);
        QCOMPARE(p11.proofBase64Url, proofs.value("kv1_vv1").toObject().value("proofBase64Url").toString());
        QCOMPARE(p11.hashHex, proofs.value("kv1_vv1").toObject().value("hashHex").toString());

        const auto p12 = E2eeCrypto::deriveVaultAuthProof(dek1, authSalt1, userId, vaultUuid, 1, 2);
        QCOMPARE(p12.proofBase64Url, proofs.value("kv1_vv2").toObject().value("proofBase64Url").toString());
        QCOMPARE(p12.hashHex, proofs.value("kv1_vv2").toObject().value("hashHex").toString());

        const auto p22 = E2eeCrypto::deriveVaultAuthProof(dek2, authSalt2, userId, vaultUuid, 2, 2);
        QCOMPARE(p22.proofBase64Url, proofs.value("kv2_vv2_pending_or_fastpath").toObject().value("proofBase64Url").toString());
        QCOMPARE(p22.hashHex, proofs.value("kv2_vv2_pending_or_fastpath").toObject().value("hashHex").toString());

        const auto p23 = E2eeCrypto::deriveVaultAuthProof(dek2, authSalt2, userId, vaultUuid, 2, 3);
        QCOMPARE(p23.proofBase64Url, proofs.value("kv2_vv3_post_finalize").toObject().value("proofBase64Url").toString());
        QCOMPARE(p23.hashHex, proofs.value("kv2_vv3_post_finalize").toObject().value("hashHex").toString());

        // 5. all task vectors decrypt + deterministic re-encrypt + AAD transplant attacks
        for (const QJsonValue &tvVal : corpus.value("taskVectors").toArray()) {
            const QJsonObject tv = tvVal.toObject();
            const QByteArray dek = tv.value("dekRef").toString() == QLatin1String("dek2") ? dek2 : dek1;
            const QJsonObject m = tv.value("meta").toObject();
            const TaskAadMeta meta{m.value("owner").toString(), m.value("taskId").toString(),
                                   m.value("clientUpdatedAt").toString(), m.value("encVersion").toInt(),
                                   m.value("keyVersion").toInt()};
            QCOMPARE(E2eeCrypto::encodeBase64Url(E2eeCrypto::buildTaskAad(meta)),
                     tv.value("expectedAadBase64Url").toString());
            const QString expectedCt = tv.value("expectedCiphertext").toString();

            const QByteArray plainBytes = E2eeCrypto::decryptTaskPayload(dek, meta, expectedCt);
            QCOMPARE(QJsonDocument::fromJson(plainBytes).object(), tv.value("payload").toObject());

            const QByteArray rSalt = E2eeCrypto::decodeBase64Url(tv.value("recordSaltBase64Url").toString());
            const QByteArray iv = E2eeCrypto::decodeBase64Url(tv.value("ivBase64Url").toString());
            QCOMPARE(E2eeCrypto::encryptTaskPayload(dek, meta, plainBytes, rSalt, iv), expectedCt);

            TaskAadMeta swapped = meta;
            swapped.taskId += QStringLiteral("_tampered");
            QVERIFY_THROWS_EXCEPTION(E2eeDecryptError, E2eeCrypto::decryptTaskPayload(dek, swapped, expectedCt));
        }

        // 6. KDF bounds fail closed
        QVERIFY_THROWS_EXCEPTION(E2eeUnsupportedKdfError, E2eeCrypto::validateKdfParams(QStringLiteral("argon2id"), 600000));
        QVERIFY_THROWS_EXCEPTION(E2eeUnsupportedKdfError, E2eeCrypto::validateKdfParams(QStringLiteral("pbkdf2-sha256"), 599999));
        QVERIFY_THROWS_EXCEPTION(E2eeUnsupportedKdfError, E2eeCrypto::validateKdfParams(QStringLiteral("pbkdf2-sha256"), 5000001));
    }

    void e2eeSyncAndVaultLifecycle() {
        struct FakeE2eeRemote : SyncRemote {
            QJsonObject status{{QStringLiteral("hasVault"), false},
                               {QStringLiteral("enrollEnabled"), true},
                               {QStringLiteral("accountMode"), QStringLiteral("legacy_opt_in")}};
            QHash<QString, QJsonObject> plaintext;
            QHash<QString, QJsonObject> encrypted;
            QHash<QString, QJsonObject> staging;
            int nextId = 1;
            bool force401 = false;

            TaskListPage listTasks(int, const QString &) override {
                return {1, 1, static_cast<int>(plaintext.size()), plaintext.values()};
            }
            QJsonObject createTask(const QJsonObject &wire) override {
                QJsonObject r = wire;
                r["id"] = QStringLiteral("pt_%1").arg(nextId++);
                plaintext.insert(r["id"].toString(), r);
                return r;
            }
            void updateTaskGuarded(const QString &, const QString &, const QJsonObject &) override {}
            void deleteTaskGuarded(const QString &, const QString &) override {}
            void confirmIdentity(const QString &) override {}
            void deleteAccountViaRoute() override {}
            void deleteTaskDirect(const QString &) override {}
            void deleteUserRecord(const QString &) override {}

            QJsonObject fetchVaultStatus() override {
                if (force401)
                    throw Unauthorized(401);
                return status;
            }
            QJsonObject createVault(const QJsonObject &req) override {
                QJsonObject v = req;
                v["id"] = QStringLiteral("v1");
                v["user"] = QStringLiteral("u1");
                v["state"] = plaintext.isEmpty() ? QStringLiteral("active") : QStringLiteral("migrating");
                v["vault_version"] = 1;
                v["key_version"] = 1;
                v["passphrase_version"] = 1;
                v["recovery_version"] = 1;
                status["hasVault"] = true;
                status["vault"] = v;
                return v;
            }
            QJsonObject patchVault(const QJsonObject &req) override {
                QJsonObject cur = status.value("vault").toObject();
                if (req.value("expected_vault_version").toInt() != cur.value("vault_version").toInt())
                    throw VaultConflict(QStringLiteral("vault_version_mismatch"));
                if (E2eeCrypto::sha256Hex(req.value("auth_proof").toString().toUtf8())
                    != cur.value("vault_auth_hash").toString()) {
                    throw SyncError(QStringLiteral("auth_proof_mismatch"));
                }
                cur["vault_version"] = cur.value("vault_version").toInt() + 1;
                if (req.contains("wrapped_dek_passphrase")) {
                    cur["passphrase_version"] = cur.value("passphrase_version").toInt() + 1;
                    cur["kdf_salt"] = req.value("kdf_salt");
                    cur["wrapped_dek_passphrase"] = req.value("wrapped_dek_passphrase");
                }
                if (req.contains("wrapped_dek_recovery")) {
                    cur["recovery_version"] = cur.value("recovery_version").toInt() + 1;
                    cur["recovery_salt"] = req.value("recovery_salt");
                    cur["wrapped_dek_recovery"] = req.value("wrapped_dek_recovery");
                }
                cur["vault_auth_hash"] = req.value("next_auth_hash");
                status["vault"] = cur;
                return cur;
            }
            QJsonObject resetVault(const QJsonObject &req) override {
                if (req.value("confirm").toString() != QLatin1String("RESET_VAULT"))
                    throw SyncError(QStringLiteral("bad_reset_confirm"));
                encrypted.clear();
                staging.clear();
                QJsonObject v = req.value("vault").toObject();
                v["id"] = QStringLiteral("v_reset");
                v["user"] = QStringLiteral("u1");
                v["state"] = QStringLiteral("active");
                v["vault_version"] = 1;
                v["key_version"] = 1;
                v["passphrase_version"] = 1;
                v["recovery_version"] = 1;
                status["hasVault"] = true;
                status["vault"] = v;
                return v;
            }
            TaskListPage fetchMigrationSource(int, int) override {
                return {1, 1, static_cast<int>(plaintext.size()), plaintext.values()};
            }
            void uploadMigrationBatch(const QJsonObject &req) override {
                for (const QJsonValue &val : req.value("items").toArray()) {
                    QJsonObject row = val.toObject();
                    const QString id = QStringLiteral("enc_%1").arg(nextId++);
                    row["id"] = id;
                    row["owner"] = QStringLiteral("u1");
                    row["created"] = QStringLiteral("2026-12-31 12:00:00.000Z");
                    row["updated"] = QStringLiteral("2026-12-31 12:00:00.000Z");
                    encrypted.insert(id, row);
                }
            }
            QJsonObject finalizeMigration() override {
                const int count = static_cast<int>(plaintext.size());
                plaintext.clear();
                QJsonObject v = status.value("vault").toObject();
                v["state"] = QStringLiteral("active");
                status["vault"] = v;
                return {{QStringLiteral("migratedCount"), count}, {QStringLiteral("vault"), v}};
            }
            void abortMigration() override {
                encrypted.clear();
                status["hasVault"] = false;
                status.remove("vault");
            }
            QJsonObject startRotation(const QJsonObject &req) override {
                QJsonObject cur = status.value("vault").toObject();
                if (E2eeCrypto::sha256Hex(req.value("auth_proof").toString().toUtf8())
                    != cur.value("vault_auth_hash").toString()) {
                    throw SyncError(QStringLiteral("rotation_start_proof_mismatch"));
                }
                staging.clear();
                cur["state"] = QStringLiteral("rotating");
                cur["vault_version"] = cur.value("vault_version").toInt() + 1;
                cur["vault_auth_hash"] = req.value("next_auth_hash");
                for (const char *k : {"pending_key_version", "pending_passphrase_version", "pending_recovery_version",
                                      "pending_kdf", "pending_kdf_params", "pending_kdf_salt", "pending_recovery_salt",
                                      "pending_vault_auth_salt", "pending_wrapped_dek_passphrase",
                                      "pending_wrapped_dek_recovery", "pending_vault_auth_hash"}) {
                    cur[QLatin1String(k)] = req.value(QLatin1String(k));
                }
                status["vault"] = cur;
                return {{QStringLiteral("state"), QStringLiteral("rotating")},
                        {QStringLiteral("remaining"), static_cast<int>(encrypted.size())},
                        {QStringLiteral("vault"), cur}};
            }
            QJsonObject fetchRotationSource(int perPage) override {
                QJsonArray out;
                for (const QJsonObject &row : encrypted) {
                    if (!staging.contains(row.value("task_id").toString()) && out.size() < perPage)
                        out << row;
                }
                return {{QStringLiteral("remaining"), static_cast<int>(out.size())}, {QStringLiteral("items"), out}};
            }
            void uploadRotationBatch(const QJsonObject &req) override {
                for (const QJsonValue &val : req.value("items").toArray()) {
                    const QJsonObject item = val.toObject();
                    staging.insert(item.value("task_id").toString(), item);
                }
            }
            QJsonObject finalizeRotation(const QJsonObject &req) override {
                QJsonObject cur = status.value("vault").toObject();
                if (E2eeCrypto::sha256Hex(req.value("pending_auth_proof").toString().toUtf8())
                    != cur.value("pending_vault_auth_hash").toString()) {
                    throw SyncError(QStringLiteral("rotation_finalize_proof_mismatch"));
                }
                for (auto it = encrypted.begin(); it != encrypted.end(); ++it) {
                    const QJsonObject st = staging.value(it->value("task_id").toString());
                    (*it)["key_version"] = st.value("key_version");
                    (*it)["ciphertext"] = st.value("ciphertext");
                }
                staging.clear();
                cur["state"] = QStringLiteral("active");
                cur["vault_version"] = cur.value("vault_version").toInt() + 1;
                cur["key_version"] = cur.value("pending_key_version");
                cur["passphrase_version"] = cur.value("pending_passphrase_version");
                cur["recovery_version"] = cur.value("pending_recovery_version");
                cur["kdf"] = cur.value("pending_kdf");
                cur["kdf_params"] = cur.value("pending_kdf_params");
                cur["kdf_salt"] = cur.value("pending_kdf_salt");
                cur["recovery_salt"] = cur.value("pending_recovery_salt");
                cur["vault_auth_salt"] = cur.value("pending_vault_auth_salt");
                cur["wrapped_dek_passphrase"] = cur.value("pending_wrapped_dek_passphrase");
                cur["wrapped_dek_recovery"] = cur.value("pending_wrapped_dek_recovery");
                cur["vault_auth_hash"] = req.value("next_new_auth_hash");
                status["vault"] = cur;
                return cur;
            }
            QJsonObject abortRotation(const QJsonObject &req) override {
                QJsonObject cur = status.value("vault").toObject();
                staging.clear();
                cur["state"] = QStringLiteral("active");
                cur["vault_version"] = cur.value("vault_version").toInt() + 1;
                cur["vault_auth_hash"] = req.value("next_auth_hash");
                status["vault"] = cur;
                return cur;
            }
            QString revokeOtherSessions() override { return QStringLiteral("refreshed-jwt"); }
            TaskListPage listEncryptedTasks(int, const QString &) override {
                return {1, 1, static_cast<int>(encrypted.size()), encrypted.values()};
            }
            QJsonObject createEncryptedTask(const QJsonObject &wire) override {
                QJsonObject r = wire;
                r["id"] = QStringLiteral("enc_%1").arg(nextId++);
                r["created"] = QStringLiteral("2026-12-31 12:00:00.000Z");
                r["updated"] = QStringLiteral("2026-12-31 12:00:00.000Z");
                encrypted.insert(r["id"].toString(), r);
                return r;
            }
            void updateEncryptedTaskGuarded(const QString &recordId, const QString &expectedVersion,
                                            const QJsonObject &wire) override {
                QJsonObject existing = encrypted.value(recordId);
                if (existing.value("client_updated_at").toString() != expectedVersion)
                    throw VersionConflict();
                if (wire.value("client_updated_at").toString() == expectedVersion)
                    throw SyncError(QStringLiteral("equal_version_not_bumped"));
                existing["client_updated_at"] = wire.value("client_updated_at");
                existing["ciphertext"] = wire.value("ciphertext");
                existing["key_version"] = wire.value("key_version");
                existing["updated"] = QStringLiteral("2026-12-31 12:05:00.000Z");
                encrypted.insert(recordId, existing);
            }
            void deleteEncryptedTaskGuarded(const QString &recordId, const QString &expectedVersion) override {
                if (encrypted.value(recordId).value("client_updated_at").toString() != expectedVersion)
                    throw VersionConflict();
                encrypted.remove(recordId);
            }
            void eraseAllEncryptedTasks() override { encrypted.clear(); }
        };

        const QDateTime now = QDateTime::fromString(QStringLiteral("2026-12-31T12:00:00.000Z"), Qt::ISODateWithMs);
        TaskStore store(QStringLiteral(":memory:"), [&] { return now; });
        FakeE2eeRemote remote;
        MemoryE2eeKeyStore keyStore;
        StoreGate gate = [&](const std::function<void(TaskStore &)> &work) { work(store); };

        // Seed 1 plaintext server task before migration
        Task seed;
        seed.id = QStringLiteral("task_e2ee_mig_1");
        seed.title = QStringLiteral("Encrypted Linux task");
        seed.urgent = true;
        seed.important = true;
        seed.createdAt = now.addSecs(-60);
        seed.updatedAt = now;
        remote.createTask(WireMapper::push(seed, QStringLiteral("other-dev"), QStringLiteral("u1"), 15));

        QString renewedToken;
        E2eeVaultManager mgr(remote, keyStore, gate, [&] { return now; },
                             [] { return QStringLiteral("u1"); },
                             [&](const QString &tok) { renewedToken = tok; });

        // 1. Enable & Migrate
        const auto enabled = mgr.enableAndMigrate(QStringLiteral("correct-horse-battery-staple"));
        QCOMPARE(enabled.vault.value("state").toString(), QStringLiteral("active"));
        QVERIFY(enabled.recoveryKey.startsWith(QLatin1String("GSD1-")));
        QVERIFY(remote.plaintext.isEmpty());
        QCOMPARE(remote.encrypted.size(), 1);

        // 2. Pull encrypted task, then push equal-timestamp edit -> must bump +1ms before encrypting
        E2eeSyncContext ctx{&keyStore, {}};
        SyncEngine engine(remote, gate, [&] { return now; }, [] { return QStringLiteral("u1"); }, 0, &ctx);
        const SyncResult pullRes = engine.run(true);
        QVERIFY(pullRes.clean());
        QCOMPARE(pullRes.pulled, 1);
        QCOMPARE(store.task(seed.id)->title, QStringLiteral("Encrypted Linux task"));
        QVERIFY(!store.encryptedSyncCursor().isEmpty());
        QVERIFY(store.syncCursor().isEmpty());

        Task edited = *store.task(seed.id);
        edited.title = QStringLiteral("Updated Encrypted Task");
        store.update(edited);
        const SyncResult pushRes = engine.run(true);
        QVERIFY(pushRes.clean());
        QCOMPARE(pushRes.pushed, 1);
        const QJsonObject updatedRec = remote.encrypted.values().first();
        QCOMPARE(updatedRec.value("client_updated_at").toString(), QStringLiteral("2026-12-31T12:00:00.001Z"));
        const QJsonObject dec = E2eeWireMapper::decrypt(updatedRec, keyStore.load(QStringLiteral("u1"))->dekBytes());
        QCOMPARE(dec.value("title").toString(), QStringLiteral("Updated Encrypted Task"));

        // 3. Locked vault pauses sync with clean() == false
        keyStore.clear();
        const SyncResult lockedRes = engine.run(true);
        QVERIFY(lockedRes.paused);
        QVERIFY(!lockedRes.clean());
        QCOMPARE(lockedRes.e2eeState, QStringLiteral("locked"));

        // 4. Unlock via recovery key, then rotate DEK (1 -> 2) with revokeOtherSessions
        mgr.unlock({}, enabled.recoveryKey);
        const auto rotated = mgr.rotateDek(QStringLiteral("rotated-passphrase-1234"), true);
        QCOMPARE(rotated.vault.value("key_version").toInt(), 2);
        QCOMPARE(renewedToken, QStringLiteral("refreshed-jwt"));
        QCOMPARE(remote.encrypted.values().first().value("key_version").toInt(), 2);

        // 5. 401 wipes DEK while preserving TOFU pin
        remote.force401 = true;
        const SyncResult authRes = engine.run(true);
        QVERIFY(authRes.sessionRefused);
        QVERIFY(!keyStore.load(QStringLiteral("u1")).has_value());
        QVERIFY(!store.e2eePinJson().isEmpty());

        // 6. eraseAllData clears both e2ee.pin and e2ee.cursor
        QVERIFY(store.eraseAllData());
        QVERIFY(store.e2eePinJson().isEmpty());
        QVERIFY(store.encryptedSyncCursor().isEmpty());
    }
};

QTEST_MAIN(GSDTests)
#include "gsd_tests.moc"
