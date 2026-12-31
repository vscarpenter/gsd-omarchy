#pragma once

#include "syncports.h"

#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

// One way to sign in, as the server offers it. The state and the verifier
// are made by the server for each attempt, and are held only in memory.
struct OAuthProvider {
    QString name;
    QString displayName;
    QString state;
    QString authUrl;
    QString codeVerifier;
};

struct AuthResult {
    QString token;
    QString userId;
    QString email;
};

// What a token says of itself: whose it is and when it ends. Read without
// checking its signature, since the server is the authority on that.
namespace Jwt {

struct Payload {
    QString userId;
    QDateTime expiresAt;
};
std::optional<Payload> decode(const QString &token);

} // namespace Jwt

// The GSD server, a PocketBase. Each call blocks the thread it is made on
// until the server has answered, so it is used from the sync's own thread
// and never from the window's. The token goes as it is, with no "Bearer".
class PocketBaseApi : public QObject, public SyncRemote {
    Q_OBJECT

public:
    PocketBaseApi(const QString &baseUrl, std::function<QString()> token, QObject *parent = nullptr);

    TaskListPage listTasks(int page, const QString &updatedCursor) override;
    QJsonObject createTask(const QJsonObject &wire) override;
    void updateTaskGuarded(const QString &recordId, const QString &expectedVersion, const QJsonObject &wire) override;
    void deleteTaskGuarded(const QString &recordId, const QString &expectedVersion) override;
    // Asks for a fresh token, which needs a valid one whatever the rules
    // of a collection say: a guest is refused here even where a listing
    // would answer with no items. The fresh token is not kept.
    void confirmIdentity(const QString &ownerId) override;
    void deleteAccountViaRoute() override;
    void deleteTaskDirect(const QString &recordId) override;
    void deleteUserRecord(const QString &userId) override;
    void revokeAllSessions() override;

    QJsonObject fetchVaultStatus() override;
    QJsonObject createVault(const QJsonObject &req) override;
    QJsonObject patchVault(const QJsonObject &req) override;
    QJsonObject resetVault(const QJsonObject &req) override;
    TaskListPage fetchMigrationSource(int page, int perPage = 50) override;
    void uploadMigrationBatch(const QJsonObject &req) override;
    QJsonObject finalizeMigration() override;
    void abortMigration() override;
    QJsonObject startRotation(const QJsonObject &req) override;
    QJsonObject fetchRotationSource(int perPage = 50) override;
    void uploadRotationBatch(const QJsonObject &req) override;
    QJsonObject finalizeRotation(const QJsonObject &req) override;
    QJsonObject abortRotation(const QJsonObject &req) override;
    QString revokeOtherSessions() override;
    TaskListPage listEncryptedTasks(int page, const QString &updatedCursor) override;
    QJsonObject createEncryptedTask(const QJsonObject &wire) override;
    void updateEncryptedTaskGuarded(const QString &recordId, const QString &expectedVersion,
                                    const QJsonObject &wire) override;
    void deleteEncryptedTaskGuarded(const QString &recordId, const QString &expectedVersion) override;
    void eraseAllEncryptedTasks() override;

    QList<OAuthProvider> authMethods();
    AuthResult authWithOAuth2(const QString &provider, const QString &code, const QString &codeVerifier,
                              const QString &redirectUrl);
    AuthResult authRefresh();

public slots:
    // Ends the request under way, which then fails as the network would.
    // Queued from another thread, it is heard while the request waits.
    void abort();

private:
    QByteArray execute(const QByteArray &verb, const QString &path, const QByteArray &body = {},
                       bool authenticated = true, int timeoutMs = 30000);

    QString m_baseUrl;
    std::function<QString()> m_token;
    // Made on first use, so that it belongs to the thread that uses it.
    QNetworkAccessManager *m_network = nullptr;
    QPointer<QNetworkReply> m_reply;
};
