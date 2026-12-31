#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>
#include <stdexcept>

class TaskStore;

// What can stop a sync run or one of its steps. The engine is plain
// sequential code on its own thread, and these carry a failure out of it.
struct SyncError : std::runtime_error {
    explicit SyncError(const QString &what) : std::runtime_error(what.toStdString()) {}
};
// HTTP 429: the whole push stops, and what waited goes on waiting.
struct RateLimited : SyncError {
    RateLimited() : SyncError(QStringLiteral("HTTP 429")) {}
};
// HTTP 412: another device wrote since the listing.
struct VersionConflict : SyncError {
    VersionConflict() : SyncError(QStringLiteral("HTTP 412")) {}
};
// HTTP 409: vault state changed (migrating/rotating/version mismatch).
struct VaultConflict : SyncError {
    explicit VaultConflict(const QString &body = {})
        : SyncError(QStringLiteral("HTTP 409: %1").arg(body.left(200))) {}
};
// HTTP 401 or 403. Only the 401 ends the session.
struct Unauthorized : SyncError {
    int code;
    explicit Unauthorized(int status) : SyncError(QStringLiteral("HTTP %1").arg(status)), code(status) {}
    bool endsSession() const { return code == 401; }
};
struct HttpError : SyncError {
    int code;
    HttpError(int status, const QString &body)
        : SyncError(QStringLiteral("HTTP %1: %2").arg(status).arg(body.left(200))), code(status) {}
};
// The server could not be reached at all.
struct NetworkError : SyncError {
    using SyncError::SyncError;
};
// A listing that could not be trusted end to end. Nothing may be deleted
// on the strength of part of one.
struct RemoteListingIncomplete : SyncError {
    using SyncError::SyncError;
};
struct NotSignedIn : SyncError {
    NotSignedIn() : SyncError(QStringLiteral("Not signed in")) {}
};
// The account this run started for signed out, or another signed in.
struct StaleSyncSession : SyncError {
    StaleSyncSession() : SyncError(QStringLiteral("Sync session ended before this write")) {}
};
// The server knows this session as another account.
struct IdentityMismatch : SyncError {
    IdentityMismatch() : SyncError(QStringLiteral("Server session belongs to a different account")) {}
};
struct MalformedRemoteVersion : SyncError {
    MalformedRemoteVersion() : SyncError(QStringLiteral("Remote task version is missing or malformed")) {}
};

// One page of the server's tasks. A record with no task id is left out of
// `items` and still counted in `totalItems`, so a listing with one never
// reads as complete.
struct TaskListPage {
    int page = 1;
    int totalPages = 1;
    int totalItems = 0;
    QList<QJsonObject> items;
};

// The server, as the engine drives it. Each call blocks, and throws one of
// the errors above when it fails.
class SyncRemote {
public:
    virtual ~SyncRemote() = default;
    // The records changed at or after the cursor, by when the server last
    // wrote each, 200 to a page.
    virtual TaskListPage listTasks(int page, const QString &updatedCursor) = 0;
    virtual QJsonObject createTask(const QJsonObject &wire) = 0;
    // Through the guarded route: refused with a 412 when the record's
    // version is no longer the expected one.
    virtual void updateTaskGuarded(const QString &recordId, const QString &expectedVersion, const QJsonObject &wire) = 0;
    virtual void deleteTaskGuarded(const QString &recordId, const QString &expectedVersion) = 0;
    // Returns only when the server knows this session as that owner. A
    // refused token lists as an empty account, so an empty listing proves
    // nothing by itself.
    virtual void confirmIdentity(const QString &ownerId) = 0;
    // Preferred account erasure: deletes tasks and user in one transaction,
    // throwing HttpError(404) where the server has no such route.
    virtual void deleteAccountViaRoute() = 0;
    // Direct deletion of one task record and then the user record, used by
    // the bounded fallback when the transactional route is absent.
    virtual void deleteTaskDirect(const QString &recordId) = 0;
    virtual void deleteUserRecord(const QString &userId) = 0;
    // Ends every session for the signed-in user by rotating their token key
    // (`DELETE /api/gsd/sessions`), throwing HttpError(404) when undeployed.
    virtual void revokeAllSessions() { throw HttpError(404, QStringLiteral("not found")); }

    // --- Optional E2EE (`GSD-E2EE-v1`) surface. Plaintext test doubles inherit the no-vault defaults. ---
    virtual QJsonObject fetchVaultStatus() {
        return {{QStringLiteral("hasVault"), false},
                {QStringLiteral("enrollEnabled"), false},
                {QStringLiteral("accountMode"), QStringLiteral("legacy_opt_in")}};
    }
    virtual QJsonObject createVault(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject patchVault(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject resetVault(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual TaskListPage fetchMigrationSource(int, int = 50) { throw HttpError(404, QStringLiteral("not found")); }
    virtual void uploadMigrationBatch(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject finalizeMigration() { throw HttpError(404, QStringLiteral("not found")); }
    virtual void abortMigration() { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject startRotation(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject fetchRotationSource(int = 50) { throw HttpError(404, QStringLiteral("not found")); }
    virtual void uploadRotationBatch(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject finalizeRotation(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject abortRotation(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QString revokeOtherSessions() { throw HttpError(404, QStringLiteral("not found")); }
    virtual TaskListPage listEncryptedTasks(int, const QString &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual QJsonObject createEncryptedTask(const QJsonObject &) { throw HttpError(404, QStringLiteral("not found")); }
    virtual void updateEncryptedTaskGuarded(const QString &, const QString &, const QJsonObject &) {
        throw HttpError(404, QStringLiteral("not found"));
    }
    virtual void deleteEncryptedTaskGuarded(const QString &, const QString &) {
        throw HttpError(404, QStringLiteral("not found"));
    }
    virtual void eraseAllEncryptedTasks() { throw HttpError(404, QStringLiteral("not found")); }
};

// The way to the store from the engine's thread: runs the work where the
// store lives and waits for it. In a test that is the same thread.
using StoreGate = std::function<void(const std::function<void(TaskStore &)> &)>;
