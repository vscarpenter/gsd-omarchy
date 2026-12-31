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

QString guardedEncryptedPath(const QString &recordId) {
    return QStringLiteral("/api/gsd/encrypted-tasks/") + QString::fromLatin1(QUrl::toPercentEncoding(recordId));
}

constexpr int kBatchTimeoutMs = 90000;

} // namespace

PocketBaseApi::PocketBaseApi(const QString &baseUrl, std::function<QString()> token, QObject *parent)
    : QObject(parent), m_baseUrl(baseUrl), m_token(std::move(token)) {}

void PocketBaseApi::abort() {
    if (m_reply)
        m_reply->abort();
}

QByteArray PocketBaseApi::execute(const QByteArray &verb, const QString &path, const QByteArray &body,
                                  bool authenticated, int timeoutMs) {
    if (!m_network)
        m_network = new QNetworkAccessManager(this);
    QNetworkRequest request{QUrl(m_baseUrl + path)};
    // A server that stops answering fails the request; it does not hold
    // the sync for ever.
    request.setTransferTimeout(timeoutMs);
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
    if (status == 409)
        throw VaultConflict(QString::fromUtf8(answer));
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

QJsonObject PocketBaseApi::fetchVaultStatus() {
    try {
        return QJsonDocument::fromJson(execute("GET", QStringLiteral("/api/gsd/e2ee/vault"))).object();
    } catch (const HttpError &err) {
        if (err.code == 404) {
            return {{QStringLiteral("hasVault"), false},
                    {QStringLiteral("enrollEnabled"), false},
                    {QStringLiteral("accountMode"), QStringLiteral("legacy_opt_in")}};
        }
        throw;
    }
}

QJsonObject PocketBaseApi::createVault(const QJsonObject &req) {
    const QJsonObject resp =
        QJsonDocument::fromJson(execute("POST", QStringLiteral("/api/gsd/e2ee/vault"), json(req))).object();
    return resp.value(QStringLiteral("vault")).toObject();
}

QJsonObject PocketBaseApi::patchVault(const QJsonObject &req) {
    const QJsonObject resp =
        QJsonDocument::fromJson(execute("PATCH", QStringLiteral("/api/gsd/e2ee/vault"), json(req))).object();
    return resp.value(QStringLiteral("vault")).toObject();
}

QJsonObject PocketBaseApi::resetVault(const QJsonObject &req) {
    const QJsonObject resp =
        QJsonDocument::fromJson(
            execute("POST", QStringLiteral("/api/gsd/e2ee/vault/reset"), json(req), true, kBatchTimeoutMs))
            .object();
    return resp.value(QStringLiteral("vault")).toObject();
}

TaskListPage PocketBaseApi::fetchMigrationSource(int page, int perPage) {
    const QByteArray raw =
        execute("GET", QStringLiteral("/api/gsd/e2ee/migration-source?page=%1&perPage=%2").arg(page).arg(perPage),
                {}, true, kBatchTimeoutMs);
    const QJsonObject envelope = QJsonDocument::fromJson(raw).object();
    TaskListPage result;
    for (const QJsonValue &item : envelope.value(QStringLiteral("items")).toArray())
        if (item.isObject() && item.toObject().value(QStringLiteral("task_id")).isString())
            result.items << item.toObject();
    result.page = envelope.value(QStringLiteral("page")).toInt(page);
    result.totalPages = envelope.value(QStringLiteral("totalPages")).toInt(1);
    result.totalItems = envelope.value(QStringLiteral("totalItems")).toInt(static_cast<int>(result.items.size()));
    return result;
}

void PocketBaseApi::uploadMigrationBatch(const QJsonObject &req) {
    execute("POST", QStringLiteral("/api/gsd/e2ee/migrate-batch"), json(req), true, kBatchTimeoutMs);
}

QJsonObject PocketBaseApi::finalizeMigration() {
    return QJsonDocument::fromJson(
               execute("POST", QStringLiteral("/api/gsd/e2ee/finalize-migration"), {}, true, kBatchTimeoutMs))
        .object();
}

void PocketBaseApi::abortMigration() {
    execute("POST", QStringLiteral("/api/gsd/e2ee/abort-migration"), {}, true, kBatchTimeoutMs);
}

QJsonObject PocketBaseApi::startRotation(const QJsonObject &req) {
    return QJsonDocument::fromJson(execute("POST", QStringLiteral("/api/gsd/e2ee/rotation/start"), json(req)))
        .object();
}

QJsonObject PocketBaseApi::fetchRotationSource(int perPage) {
    return QJsonDocument::fromJson(
               execute("GET", QStringLiteral("/api/gsd/e2ee/rotation/source?perPage=%1").arg(perPage), {}, true,
                       kBatchTimeoutMs))
        .object();
}

void PocketBaseApi::uploadRotationBatch(const QJsonObject &req) {
    execute("POST", QStringLiteral("/api/gsd/e2ee/rotation/batch"), json(req), true, kBatchTimeoutMs);
}

QJsonObject PocketBaseApi::finalizeRotation(const QJsonObject &req) {
    const QJsonObject resp =
        QJsonDocument::fromJson(
            execute("POST", QStringLiteral("/api/gsd/e2ee/rotation/finalize"), json(req), true, kBatchTimeoutMs))
            .object();
    return resp.value(QStringLiteral("vault")).toObject();
}

QJsonObject PocketBaseApi::abortRotation(const QJsonObject &req) {
    const QJsonObject resp =
        QJsonDocument::fromJson(
            execute("POST", QStringLiteral("/api/gsd/e2ee/rotation/abort"), json(req), true, kBatchTimeoutMs))
            .object();
    return resp.value(QStringLiteral("vault")).toObject();
}

QString PocketBaseApi::revokeOtherSessions() {
    const QJsonObject resp =
        QJsonDocument::fromJson(execute("POST", QStringLiteral("/api/gsd/sessions/revoke-others"))).object();
    return resp.value(QStringLiteral("token")).toString();
}

TaskListPage PocketBaseApi::listEncryptedTasks(int page, const QString &updatedCursor) {
    const QString filter =
        QString::fromLatin1(QUrl::toPercentEncoding(QStringLiteral("updated >= \"%1\"").arg(updatedCursor)));
    const QByteArray raw = execute(
        "GET",
        QStringLiteral("/api/collections/encrypted_tasks/records?page=%1&perPage=200&sort=updated,id&filter=%2")
            .arg(page)
            .arg(filter));
    const QJsonObject envelope = QJsonDocument::fromJson(raw).object();
    TaskListPage result;
    for (const QJsonValue &item : envelope.value(QStringLiteral("items")).toArray())
        if (item.isObject() && item.toObject().value(QStringLiteral("task_id")).isString())
            result.items << item.toObject();
    result.page = envelope.value(QStringLiteral("page")).toInt(page);
    result.totalPages = envelope.value(QStringLiteral("totalPages")).toInt(1);
    result.totalItems = envelope.value(QStringLiteral("totalItems")).toInt(static_cast<int>(result.items.size()));
    return result;
}

QJsonObject PocketBaseApi::createEncryptedTask(const QJsonObject &wire) {
    const QJsonObject created =
        QJsonDocument::fromJson(
            execute("POST", QStringLiteral("/api/collections/encrypted_tasks/records"), json(wire)))
            .object();
    if (!created.value(QStringLiteral("id")).isString() || !created.value(QStringLiteral("task_id")).isString())
        throw HttpError(200, QStringLiteral("unparseable encrypted create response"));
    return created;
}

void PocketBaseApi::updateEncryptedTaskGuarded(const QString &recordId, const QString &expectedVersion,
                                               const QJsonObject &wire) {
    execute("PATCH", guardedEncryptedPath(recordId), json({{"expected_version", expectedVersion}, {"data", wire}}));
}

void PocketBaseApi::deleteEncryptedTaskGuarded(const QString &recordId, const QString &expectedVersion) {
    execute("DELETE", guardedEncryptedPath(recordId), json({{"expected_version", expectedVersion}}));
}

void PocketBaseApi::eraseAllEncryptedTasks() {
    execute("DELETE", QStringLiteral("/api/gsd/encrypted-tasks"), {}, true, kBatchTimeoutMs);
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
