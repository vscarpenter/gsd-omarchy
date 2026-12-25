#include "realtime.h"

#include "taskstore.h"
#include "wire.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

std::optional<SseEvent> SseParser::feedLine(const QString &line) {
    if (line.isEmpty()) {
        if (!m_any)
            return std::nullopt;
        SseEvent complete = m_event;
        complete.data = m_data.join(QLatin1Char('\n'));
        m_event = {};
        m_data.clear();
        m_any = false;
        return complete;
    }
    const qsizetype colon = line.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return std::nullopt; // a heartbeat, or no field at all
    const QStringView field = QStringView(line).left(colon);
    QString value = line.mid(colon + 1);
    if (value.startsWith(QLatin1Char(' ')))
        value.remove(0, 1);
    if (field == QLatin1String("id")) {
        m_event.id = value;
    } else if (field == QLatin1String("event")) {
        m_event.event = value;
    } else if (field == QLatin1String("data")) {
        m_data << value;
    } else {
        return std::nullopt;
    }
    m_any = true;
    return std::nullopt;
}

QString SseParser::clientId(const SseEvent &event) {
    return QJsonDocument::fromJson(event.data.toUtf8()).object().value("clientId").toString();
}

RealtimeDecision decideRealtime(const QString &action, const QJsonObject &record, const QString &ownUserId,
                                const QString &ownDeviceId, const QSet<QString> &pendingDeleteTaskIds,
                                const QSet<QString> &queuedTaskIds) {
    const QString owner = record.value("owner").toString();
    if (!owner.isEmpty() && owner != ownUserId)
        return RealtimeDecision::Drop;
    const QString taskId = record.value("task_id").toString();
    if (action == QLatin1String("create") || action == QLatin1String("update")) {
        if (record.value("device_id").toString() == ownDeviceId || pendingDeleteTaskIds.contains(taskId))
            return RealtimeDecision::Drop;
        return RealtimeDecision::Upsert;
    }
    if (action == QLatin1String("delete"))
        return queuedTaskIds.contains(taskId) ? RealtimeDecision::Drop : RealtimeDecision::Delete;
    return RealtimeDecision::Drop;
}

QString applyRealtimeEvent(TaskStore &store, const QString &action, const QJsonObject &record,
                           const QString &ownUserId, const QDateTime &now) {
    if (!record.value("task_id").isString())
        return {};
    QSet<QString> pendingDeletes;
    QSet<QString> queued;
    bool queuedWrite = false;
    const QString taskId = record.value("task_id").toString();
    for (const QueueItem &item : store.pendingQueue()) {
        queued << item.taskId;
        if (item.op == QueueItem::Op::Delete)
            pendingDeletes << item.taskId;
        else if (item.taskId == taskId)
            queuedWrite = true;
    }
    for (const QueueItem &item : store.failedQueue()) {
        queued << item.taskId;
        if (item.op != QueueItem::Op::Delete && item.taskId == taskId)
            queuedWrite = true;
    }
    switch (decideRealtime(action, record, ownUserId, store.deviceId(), pendingDeletes, queued)) {
    case RealtimeDecision::Drop:
        return {};
    case RealtimeDecision::Delete:
        // Gone for good, as the device that deleted it has it in its
        // trash. A task that is not here has nothing to remove, and what
        // is archived or in the trash here is left as it is, as by a pull.
        return store.task(taskId) && store.deleteFromRemote(taskId) ? taskId : QString();
    case RealtimeDecision::Upsert:
        break;
    }
    const std::optional<Task> existing = store.task(taskId);
    const std::optional<Task> buried = existing ? existing : store.buriedTask(taskId);
    const std::optional<Task> mapped = WireMapper::pull(record, buried ? &*buried : nullptr);
    if (!mapped)
        return {};
    // Archived or deleted here: only an edit strictly newer than that
    // brings the task back, and then its tombstone goes.
    if (const std::optional<qint64> tombstone = store.tombstoneAtMs(taskId)) {
        if (!RemoteStamp::isNewer(mapped->updatedAt, *tombstone, now))
            return {};
        store.removeTombstone(taskId);
    }
    // A stamp from the far future does not overrule a write that waits.
    if (RemoteStamp::isPastCeiling(mapped->updatedAt, now) && queuedWrite)
        return {};
    Task incoming = *mapped;
    incoming.updatedAt = RemoteStamp::capped(mapped->updatedAt, now);
    if (existing && incoming.updatedAt.toMSecsSinceEpoch() <= existing->updatedAt.toMSecsSinceEpoch())
        return {};
    return store.upsertFromRemote(incoming) ? taskId : QString();
}

RealtimeClient::RealtimeClient(const QString &baseUrl, std::function<QString()> token, QObject *parent)
    : QObject(parent), m_baseUrl(baseUrl), m_token(std::move(token)) {}

RealtimeClient::~RealtimeClient() {
    stop();
}

void RealtimeClient::start() {
    stop();
    QNetworkRequest request{QUrl(m_baseUrl + QStringLiteral("/api/realtime"))};
    request.setRawHeader("Accept", "text/event-stream");
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    // The server keeps a stream alive or ends it itself well within this
    // time. One that is silent for longer is a connection that died
    // without saying so, as after a sleep, and is given up on.
    request.setTransferTimeout(6 * 60 * 1000);
    m_stream = m_network.get(request);
    connect(m_stream, &QNetworkReply::readyRead, this, &RealtimeClient::read);
    connect(m_stream, &QNetworkReply::finished, this, &RealtimeClient::fail);
}

void RealtimeClient::stop() {
    for (QNetworkReply *reply : {m_stream.data(), m_subscribe.data()}) {
        if (!reply)
            continue;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    m_stream = nullptr;
    m_subscribe = nullptr;
    m_parser = {};
    m_buffer.clear();
    m_subscribed = false;
}

// The stream ended, by the server's doing or the network's, or would not
// open, or what it said could not be used.
void RealtimeClient::fail() {
    if (!m_stream)
        return;
    const bool wasSubscribed = m_subscribed;
    stop();
    emit ended(wasSubscribed);
}

void RealtimeClient::read() {
    if (m_stream->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        fail();
        return;
    }
    m_buffer += m_stream->readAll();
    // No line of a stream is this long; one that is, is not a stream.
    if (m_buffer.size() > 4 * 1024 * 1024) {
        fail();
        return;
    }
    qsizetype end;
    while (m_stream && (end = m_buffer.indexOf('\n')) >= 0) {
        QByteArray line = m_buffer.left(end);
        m_buffer.remove(0, end + 1);
        if (line.endsWith('\r'))
            line.chop(1);
        if (const std::optional<SseEvent> event = m_parser.feedLine(QString::fromUtf8(line)))
            handle(*event);
    }
}

void RealtimeClient::handle(const SseEvent &event) {
    if (event.event == QLatin1String("PB_CONNECT")) {
        const QString clientId = SseParser::clientId(event);
        if (clientId.isEmpty()) {
            fail();
            return;
        }
        // Subscribing is what the sign-in is for: the server sends this
        // stream only what the token's owner may read.
        QNetworkRequest request{QUrl(m_baseUrl + QStringLiteral("/api/realtime"))};
        request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
        request.setTransferTimeout(30000);
        if (const QString token = m_token(); !token.isEmpty())
            request.setRawHeader("Authorization", token.toUtf8());
        const QJsonObject body{{"clientId", clientId}, {"subscriptions", QJsonArray{QStringLiteral("tasks")}}};
        m_subscribe = m_network.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
        connect(m_subscribe, &QNetworkReply::finished, this, [this, reply = m_subscribe.data()] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            m_subscribe = nullptr;
            if (status < 200 || status >= 300) {
                fail();
                return;
            }
            m_subscribed = true;
            emit subscribed();
        });
        return;
    }
    if (event.event != QLatin1String("tasks") || !m_subscribed)
        return;
    const QJsonObject change = QJsonDocument::fromJson(event.data.toUtf8()).object();
    const QString action = change.value("action").toString();
    if (action.isEmpty() || !change.value("record").isObject())
        return;
    emit taskEvent(action, change.value("record").toObject());
}
