#pragma once

#include "e2eecrypto.h"
#include "e2eekeystore.h"
#include "syncports.h"

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <functional>
#include <optional>

enum class E2eeStateKind {
    Plaintext,
    Active,
    Locked,
    Migrating,
    Rotating,
    KeyVersionMismatch,
    VaultChanged,
    PinDowngrade,
    PinRollback,
    UnsupportedKdf,
};

struct E2eeStatus {
    E2eeStateKind kind = E2eeStateKind::Plaintext;
    bool enrollEnabled = false;
    QString accountMode = QStringLiteral("legacy_opt_in");
    QJsonObject vault;
    int keyVersion = 0;
    int localKeyVersion = 0;
    QString expectedVaultUuid;
    QString reason;

    bool pausesSync() const {
        return kind != E2eeStateKind::Plaintext && kind != E2eeStateKind::Active;
    }
    bool isSecurityAlarm() const {
        return kind == E2eeStateKind::VaultChanged || kind == E2eeStateKind::PinDowngrade
               || kind == E2eeStateKind::PinRollback || kind == E2eeStateKind::UnsupportedKdf;
    }
    QString stateName() const;
};

struct E2eeProgress {
    int completed = 0;
    int total = 0;
};

struct E2eeSyncContext {
    E2eeKeyStore *keyStore = nullptr;
    std::function<void(const E2eeStatus &)> onStatusEvaluated;
};

namespace E2eeStateEvaluator {

E2eeStatus evaluate(const QString &ownerId, const QJsonObject &statusResponse,
                    const std::optional<E2eePin> &pin, const std::optional<StoredE2eeKey> &storedKey);

bool verifyStoredKey(const QString &ownerId, const QJsonObject &vault, const StoredE2eeKey &storedKey);

std::optional<E2eePin> loadPin(TaskStore &store, const QString &ownerId);
void savePin(TaskStore &store, const E2eePin &pin);
void clearPin(TaskStore &store);

} // namespace E2eeStateEvaluator

// Full client-side `GSD-E2EE-v1` vault lifecycle manager (runs sequentially on the sync worker thread).
class E2eeVaultManager {
public:
    using ProgressCallback = std::function<void(const E2eeProgress &)>;
    using TokenUpdatedCallback = std::function<void(const QString &)>;

    E2eeVaultManager(SyncRemote &remote, E2eeKeyStore &keyStore, StoreGate gate,
                     std::function<QDateTime()> clock, std::function<QString()> ownerId,
                     TokenUpdatedCallback onNewToken = {});

    E2eeStatus refreshStatus();

    struct VaultWithRecovery {
        QJsonObject vault;
        QString recoveryKey;
    };

    VaultWithRecovery enableAndMigrate(const QString &passphrase, const ProgressCallback &onProgress = {},
                                       const QByteArray &fixedRecoveryRaw = {});
    QJsonObject resumeMigration(const QString &passphrase, const QString &recoveryKey,
                                const ProgressCallback &onProgress = {});
    void abortMigration();

    QJsonObject unlock(const QString &passphrase, const QString &recoveryKey);
    QJsonObject changePassphrase(const QString &currentPassphrase, const QString &newPassphrase);
    QJsonObject resetPassphraseFromUnlockedDevice(const QString &newPassphrase);
    VaultWithRecovery regenerateRecoveryKey();
    QString exportMcpKeyJson();

    VaultWithRecovery rotateDek(const QString &newPassphrase, bool revokeOtherSessions,
                                const ProgressCallback &onProgress = {});
    QJsonObject abortRotation();

    VaultWithRecovery resetVault(const QString &newPassphrase);
    QJsonObject acknowledgeVaultChanged(const QString &passphrase, const QString &recoveryKey);

private:
    QString requireOwner();
    void requirePassphraseLength(const QString &passphrase);
    QJsonObject requireActiveVault();
    QByteArray requireVerifiedLocalDek(const QString &ownerId, const QJsonObject &vault);
    void persistUnlockedKey(const QString &ownerId, const QJsonObject &vault, const QByteArray &dek);
    void updatePinIfNewer(const QString &ownerId, const QJsonObject &vault);
    QByteArray unwrapDekWithCredential(const QString &ownerId, const QJsonObject &vault,
                                       const QString &passphrase, const QString &recoveryKey);
    QJsonObject rewrapPassphrase(const QString &ownerId, const QJsonObject &vault, const QByteArray &dek,
                                 const QString &newPassphrase);
    QJsonObject drainAndFinalizeMigration(const QString &ownerId, const QString &deviceId, const QJsonObject &vault,
                                          const QByteArray &dek, const ProgressCallback &onProgress);

    SyncRemote &m_remote;
    E2eeKeyStore &m_keyStore;
    StoreGate m_gate;
    std::function<QDateTime()> m_clock;
    std::function<QString()> m_ownerId;
    TokenUpdatedCallback m_onNewToken;
};
