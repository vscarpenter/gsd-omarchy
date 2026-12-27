#include "pocketbase.h"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimeZone>
#include <QUrl>

namespace Jwt {

std::optional<Payload> decode(const QString &token) {
    const QStringList segments = token.split(QLatin1Char('.'));
    if (segments.size() != 3)
        return std::nullopt;
    const QJsonObject payload =
        QJsonDocument::fromJson(QByteArray::fromBase64(segments[1].toLatin1(), QByteArray::Base64UrlEncoding)).object();
    const QString id = payload.value("id").toString();
    if (id.isEmpty() || !payload.value("exp").isDouble())
        return std::nullopt;
    return Payload{id, QDateTime::fromSecsSinceEpoch(static_cast<qint64>(payload.value("exp").toDouble()), QTimeZone::UTC)};
}

} // namespace Jwt

namespace {

QByteArray json(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

AuthResult authResult(const QByteArray &raw) {
    const QJsonObject answer = QJsonDocument::fromJson(raw).object();
    const QJsonObject record = answer.value("record").toObject();
    return {answer.value("token").toString(), record.value("id").toString(), record.value("email").toString()};
}

QString guardedPath(const QString &recordId) {
    return QStringLiteral("/api/gsd/tasks/") + QString::fromLatin1(QUrl::toPercentEncoding(recordId));
}

} // namespace

PocketBaseApi::PocketBaseApi(const QString &baseUrl, std::function<QString()> token, QObject *parent)
    : QObject(parent), m_baseUrl(baseUrl), m_token(std::move(token)) {}

void PocketBaseApi::abort() {
    if (m_reply)
        m_reply->abort();
}

QByteArray PocketBaseApi::execute(const QByteArray &verb, const QString &path, const QByteArray &body, bool authenticated) {
    if (!m_network)
        m_network = new QNetworkAccessManager(this);
    QNetworkRequest request{QUrl(m_baseUrl + path)};
    // A server that stops answering fails the request; it does not hold
    // the sync for ever.
    request.setTransferTimeout(30000);
    if (authenticated) {
        if (const QString token = m_token(); !token.isEmpty())
            request.setRawHeader("Authorization", token.toUtf8());
    }
    if (verb != "GET" && !body.isEmpty())
        request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    QNetworkReply *reply = verb == "GET" ? m_network->get(request) : m_network->sendCustomRequest(request, verb, body);
    m_reply = reply;
    QEventLoop waiting;
    QObject::connect(reply, &QNetworkReply::finished, &waiting, &QEventLoop::quit);
    waiting.exec();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray answer = reply->readAll();
    const QString failure = reply->errorString();
    reply->deleteLater();
    if (status == 0)
        throw NetworkError(failure);
    if (status >= 200 && status < 300)
        return answer;
    if (status == 429)
        throw RateLimited();
    if (status == 412)
        throw VersionConflict();
    if (status == 401 || status == 403)
        throw Unauthorized(status);
    throw HttpError(status, QString::fromUtf8(answer));
}

TaskListPage PocketBaseApi::listTasks(int page, const QString &updatedCursor) {
    const QString filter =
        QString::fromLatin1(QUrl::toPercentEncoding(QStringLiteral("updated >= \"%1\"").arg(updatedCursor)));
    const QByteArray raw = execute(
        "GET", QStringLiteral("/api/collections/tasks/records?page=%1&perPage=200&sort=updated,id&filter=%2").arg(page).arg(filter));
    const QJsonObject envelope = QJsonDocument::fromJson(raw).object();
    TaskListPage result;
    // A record that cannot be read is left out here and still counted by
    // the server, so the listing it was in is never taken for whole.
    for (const QJsonValue &item : envelope.value("items").toArray())
        if (item.isObject() && item.toObject().value("task_id").isString())
            result.items << item.toObject();
    result.page = envelope.value("page").toInt(page);
    result.totalPages = envelope.value("totalPages").toInt(1);
    result.totalItems = envelope.value("totalItems").toInt(static_cast<int>(result.items.size()));
    return result;
}

QJsonObject PocketBaseApi::createTask(const QJsonObject &wire) {
    QJsonObject record = wire;
    record.remove("id");
    const QJsonObject created =
        QJsonDocument::fromJson(execute("POST", QStringLiteral("/api/collections/tasks/records"), json(record))).object();
    if (!created.value("id").isString() || !created.value("task_id").isString())
        throw HttpError(200, QStringLiteral("unparseable create response"));
    return created;
}

void PocketBaseApi::updateTaskGuarded(const QString &recordId, const QString &expectedVersion, const QJsonObject &wire) {
    // The server refuses keys it does not list, so the record's id and
    // the dates it keeps itself stay out of the data.
    QJsonObject data = wire;
    for (const char *key : {"id", "created", "updated"})
        data.remove(QLatin1String(key));
    execute("PATCH", guardedPath(recordId), json({{"expected_version", expectedVersion}, {"data", data}}));
}

void PocketBaseApi::deleteTaskGuarded(const QString &recordId, const QString &expectedVersion) {
    execute("DELETE", guardedPath(recordId), json({{"expected_version", expectedVersion}}));
}

void PocketBaseApi::confirmIdentity(const QString &ownerId) {
    if (authRefresh().userId != ownerId)
        throw IdentityMismatch();
}

void PocketBaseApi::deleteAccountViaRoute() {
    execute("DELETE", QStringLiteral("/api/gsd/account"));
}

void PocketBaseApi::deleteTaskDirect(const QString &recordId) {
    execute("DELETE",
            QStringLiteral("/api/collections/tasks/records/") + QString::fromLatin1(QUrl::toPercentEncoding(recordId)));
}

void PocketBaseApi::deleteUserRecord(const QString &userId) {
    execute("DELETE",
            QStringLiteral("/api/collections/users/records/") + QString::fromLatin1(QUrl::toPercentEncoding(userId)));
}

void PocketBaseApi::revokeAllSessions() {
    execute("DELETE", QStringLiteral("/api/gsd/sessions"));
}

QList<OAuthProvider> PocketBaseApi::authMethods() {
    const QByteArray raw = execute("GET", QStringLiteral("/api/collections/users/auth-methods"), {}, false);
    QList<OAuthProvider> providers;
    for (const QJsonValue &item : QJsonDocument::fromJson(raw).object().value("oauth2").toObject().value("providers").toArray()) {
        const QJsonObject provider = item.toObject();
        if (provider.value("name").toString().isEmpty())
            continue;
        providers << OAuthProvider{provider.value("name").toString(), provider.value("displayName").toString(),
                                   provider.value("state").toString(), provider.value("authURL").toString(),
                                   provider.value("codeVerifier").toString()};
    }
    return providers;
}

AuthResult PocketBaseApi::authWithOAuth2(const QString &provider, const QString &code, const QString &codeVerifier,
                                         const QString &redirectUrl) {
    return authResult(execute("POST", QStringLiteral("/api/collections/users/auth-with-oauth2"),
                              json({{"provider", provider}, {"code", code}, {"codeVerifier", codeVerifier}, {"redirectURL", redirectUrl}}),
                              false));
}

AuthResult PocketBaseApi::authRefresh() {
    return authResult(execute("POST", QStringLiteral("/api/collections/users/auth-refresh")));
}
