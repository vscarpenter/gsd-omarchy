#include "e2eevault.h"

#include "taskstore.h"
#include "wire.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>
#include <algorithm>

QString E2eeStatus::stateName() const {
    switch (kind) {
    case E2eeStateKind::Plaintext:
        return QStringLiteral("plaintext");
    case E2eeStateKind::Active:
        return QStringLiteral("active");
    case E2eeStateKind::Locked:
        return QStringLiteral("locked");
    case E2eeStateKind::Migrating:
        return QStringLiteral("migrating");
    case E2eeStateKind::Rotating:
        return QStringLiteral("rotating");
    case E2eeStateKind::KeyVersionMismatch:
        return QStringLiteral("key_version_mismatch");
    case E2eeStateKind::VaultChanged:
        return QStringLiteral("vault_changed");
    case E2eeStateKind::PinDowngrade:
        return QStringLiteral("pin_downgrade");
    case E2eeStateKind::PinRollback:
        return QStringLiteral("pin_rollback");
    case E2eeStateKind::UnsupportedKdf:
        return QStringLiteral("unsupported_kdf");
    }
    return QStringLiteral("plaintext");
}

namespace E2eeStateEvaluator {

bool verifyStoredKey(const QString &ownerId, const QJsonObject &vault, const StoredE2eeKey &storedKey) {
    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(0);
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(0);
    if (storedKey.ownerId != ownerId || storedKey.vaultUuid != vaultUuid || storedKey.keyVersion != keyVersion)
        return false;
    try {
        const QByteArray dek = storedKey.dekBytes();
        const QByteArray authSalt = E2eeCrypto::decodeBase64Url(vault.value(QStringLiteral("vault_auth_salt")).toString());
        const VaultAuthProof proof =
            E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion);
        return E2eeCrypto::constantTimeEqual(proof.hashHex.toUtf8(),
                                             vault.value(QStringLiteral("vault_auth_hash")).toString().toUtf8());
    } catch (...) {
        return false;
    }
}

E2eeStatus evaluate(const QString &ownerId, const QJsonObject &statusResponse,
                    const std::optional<E2eePin> &pin, const std::optional<StoredE2eeKey> &storedKey) {
    E2eeStatus out;
    out.enrollEnabled = statusResponse.value(QStringLiteral("enrollEnabled")).toBool(false);
    out.accountMode = statusResponse.value(QStringLiteral("accountMode")).toString(QStringLiteral("legacy_opt_in"));

    const bool hasVault = statusResponse.value(QStringLiteral("hasVault")).toBool(false);
    const QJsonObject vault = statusResponse.value(QStringLiteral("vault")).toObject();
    if (!hasVault || vault.isEmpty()) {
        if (pin && pin->ownerId == ownerId) {
            out.kind = E2eeStateKind::PinDowngrade;
            out.expectedVaultUuid = pin->vaultUuid;
            return out;
        }
        out.kind = E2eeStateKind::Plaintext;
        return out;
    }

    out.vault = vault;
    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(0);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(0);
    out.keyVersion = keyVersion;

    if (pin && pin->ownerId == ownerId) {
        if (pin->vaultUuid != vaultUuid) {
            out.kind = E2eeStateKind::VaultChanged;
            out.expectedVaultUuid = pin->vaultUuid;
            return out;
        }
        if (vaultVersion < pin->vaultVersion || keyVersion < pin->keyVersion) {
            out.kind = E2eeStateKind::PinRollback;
            out.expectedVaultUuid = pin->vaultUuid;
            return out;
        }
    }

    const QString kdf = vault.value(QStringLiteral("kdf")).toString();
    const int iterations = vault.value(QStringLiteral("kdf_params")).toObject().value(QStringLiteral("iterations")).toInt(0);
    try {
        E2eeCrypto::validateKdfParams(kdf, iterations);
    } catch (const E2eeUnsupportedKdfError &err) {
        out.kind = E2eeStateKind::UnsupportedKdf;
        out.reason = QString::fromStdString(err.what());
        return out;
    }

    const QString state = vault.value(QStringLiteral("state")).toString();
    if (state == QLatin1String("migrating")) {
        out.kind = E2eeStateKind::Migrating;
        return out;
    }
    if (state == QLatin1String("rotating")) {
        out.kind = E2eeStateKind::Rotating;
        return out;
    }
    if (state != QLatin1String("active")) {
        out.kind = E2eeStateKind::Locked;
        return out;
    }

    if (!storedKey || storedKey->ownerId != ownerId || storedKey->vaultUuid != vaultUuid) {
        out.kind = E2eeStateKind::Locked;
        return out;
    }
    if (storedKey->keyVersion != keyVersion) {
        out.kind = E2eeStateKind::KeyVersionMismatch;
        out.localKeyVersion = storedKey->keyVersion;
        return out;
    }
    if (!verifyStoredKey(ownerId, vault, *storedKey)) {
        out.kind = E2eeStateKind::Locked;
        return out;
    }
    out.kind = E2eeStateKind::Active;
    return out;
}

std::optional<E2eePin> loadPin(TaskStore &store, const QString &ownerId) {
    const QString raw = store.e2eePinJson();
    if (raw.isEmpty())
        return std::nullopt;
    const auto pin = E2eePin::fromJson(QJsonDocument::fromJson(raw.toUtf8()).object());
    if (!pin || pin->ownerId != ownerId)
        return std::nullopt;
    return pin;
}

void savePin(TaskStore &store, const E2eePin &pin) {
    store.setE2eePinJson(QString::fromUtf8(QJsonDocument(pin.toJson()).toJson(QJsonDocument::Compact)));
}

void clearPin(TaskStore &store) {
    store.setE2eePinJson(QString());
}

} // namespace E2eeStateEvaluator

E2eeVaultManager::E2eeVaultManager(SyncRemote &remote, E2eeKeyStore &keyStore, StoreGate gate,
                                   std::function<QDateTime()> clock, std::function<QString()> ownerId,
                                   TokenUpdatedCallback onNewToken)
    : m_remote(remote), m_keyStore(keyStore), m_gate(std::move(gate)), m_clock(std::move(clock)),
      m_ownerId(std::move(ownerId)), m_onNewToken(std::move(onNewToken)) {}

QString E2eeVaultManager::requireOwner() {
    const QString owner = m_ownerId();
    if (owner.isEmpty())
        throw SyncError(QStringLiteral("Sign in to manage end-to-end encryption."));
    return owner;
}

void E2eeVaultManager::requirePassphraseLength(const QString &passphrase) {
    if (passphrase.size() < 12)
        throw SyncError(QStringLiteral("Encryption passphrase must be at least 12 characters."));
}

QJsonObject E2eeVaultManager::requireActiveVault() {
    const QJsonObject status = m_remote.fetchVaultStatus();
    const QJsonObject vault = status.value(QStringLiteral("vault")).toObject();
    if (!status.value(QStringLiteral("hasVault")).toBool(false)
        || vault.value(QStringLiteral("state")).toString() != QLatin1String("active")) {
        throw SyncError(QStringLiteral("Your encryption vault must be active and unlocked."));
    }
    return vault;
}

QByteArray E2eeVaultManager::requireVerifiedLocalDek(const QString &ownerId, const QJsonObject &vault) {
    const auto stored = m_keyStore.load(ownerId);
    if (!stored || !E2eeStateEvaluator::verifyStoredKey(ownerId, vault, *stored))
        throw SyncError(QStringLiteral("Unlock your encryption vault first."));
    return stored->dekBytes();
}

void E2eeVaultManager::persistUnlockedKey(const QString &ownerId, const QJsonObject &vault, const QByteArray &dek) {
    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    m_keyStore.save(StoredE2eeKey{ownerId, vaultUuid, keyVersion, E2eeCrypto::encodeBase64Url(dek)});
    m_gate([&](TaskStore &s) {
        E2eeStateEvaluator::savePin(s, E2eePin{ownerId, vaultUuid, vaultVersion, keyVersion});
    });
}

void E2eeVaultManager::updatePinIfNewer(const QString &ownerId, const QJsonObject &vault) {
    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    m_gate([&](TaskStore &s) {
        const auto existing = E2eeStateEvaluator::loadPin(s, ownerId);
        if (!existing || existing->vaultVersion != vaultVersion || existing->keyVersion != keyVersion)
            E2eeStateEvaluator::savePin(s, E2eePin{ownerId, vaultUuid, vaultVersion, keyVersion});
    });
}

E2eeStatus E2eeVaultManager::refreshStatus() {
    const QString ownerId = requireOwner();
    const QJsonObject resp = m_remote.fetchVaultStatus();
    std::optional<E2eePin> pin;
    m_gate([&](TaskStore &s) { pin = E2eeStateEvaluator::loadPin(s, ownerId); });
    const auto storedKey = m_keyStore.load(ownerId);
    const E2eeStatus status = E2eeStateEvaluator::evaluate(ownerId, resp, pin, storedKey);
    if (status.kind == E2eeStateKind::Active)
        updatePinIfNewer(ownerId, status.vault);
    return status;
}

E2eeVaultManager::VaultWithRecovery E2eeVaultManager::enableAndMigrate(const QString &passphrase,
                                                                       const ProgressCallback &onProgress,
                                                                       const QByteArray &fixedRecoveryRaw) {
    requirePassphraseLength(passphrase);
    const QString ownerId = requireOwner();
    QString deviceId;
    m_gate([&](TaskStore &s) { deviceId = s.deviceId(); });

    const QByteArray dek = E2eeCrypto::randomBytes(E2eeConstants::dekBytes);
    const QByteArray recRaw = fixedRecoveryRaw.isEmpty() ? E2eeCrypto::randomBytes(E2eeConstants::recoveryKeyBytes)
                                                         : fixedRecoveryRaw;
    const QString formattedRecovery = E2eeCrypto::formatRecoveryKey(recRaw);
    const QString vaultUuid = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
    const QByteArray kdfSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QByteArray recSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QByteArray authSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QString kdfSaltB64 = E2eeCrypto::encodeBase64Url(kdfSalt);
    const QString recSaltB64 = E2eeCrypto::encodeBase64Url(recSalt);
    const QString authSaltB64 = E2eeCrypto::encodeBase64Url(authSalt);

    const QByteArray passKek = E2eeCrypto::derivePassphraseKek(passphrase, kdfSalt, E2eeConstants::pbkdf2DefaultIterations);
    const QByteArray recKek = E2eeCrypto::deriveRecoveryKek(recRaw, recSalt, ownerId, vaultUuid);
    const QByteArray passAad = E2eeCrypto::buildPassphraseWrapAad(
        ownerId, vaultUuid, 1, 1, QStringLiteral("pbkdf2-sha256"), E2eeConstants::pbkdf2DefaultIterations, kdfSaltB64);
    const QByteArray recAad = E2eeCrypto::buildRecoveryWrapAad(ownerId, vaultUuid, 1, 1, recSaltB64);
    const VaultAuthProof authProof = E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, 1, 1);

    const QJsonObject req{
        {QStringLiteral("vault_uuid"), vaultUuid},
        {QStringLiteral("kdf"), QStringLiteral("pbkdf2-sha256")},
        {QStringLiteral("kdf_params"), QJsonObject{{QStringLiteral("iterations"), E2eeConstants::pbkdf2DefaultIterations}}},
        {QStringLiteral("kdf_salt"), kdfSaltB64},
        {QStringLiteral("recovery_salt"), recSaltB64},
        {QStringLiteral("vault_auth_salt"), authSaltB64},
        {QStringLiteral("wrapped_dek_passphrase"), E2eeCrypto::wrapDek(dek, passKek, passAad)},
        {QStringLiteral("wrapped_dek_recovery"), E2eeCrypto::wrapDek(dek, recKek, recAad)},
        {QStringLiteral("vault_auth_hash"), authProof.hashHex},
        {QStringLiteral("device_id"), deviceId},
    };
    QJsonObject vault = m_remote.createVault(req);
    persistUnlockedKey(ownerId, vault, dek);

    if (vault.value(QStringLiteral("state")).toString() == QLatin1String("migrating")) {
        vault = drainAndFinalizeMigration(ownerId, deviceId, vault, dek, onProgress);
        persistUnlockedKey(ownerId, vault, dek);
    }
    return {vault, formattedRecovery};
}

QJsonObject E2eeVaultManager::resumeMigration(const QString &passphrase, const QString &recoveryKey,
                                              const ProgressCallback &onProgress) {
    const QString ownerId = requireOwner();
    QString deviceId;
    m_gate([&](TaskStore &s) { deviceId = s.deviceId(); });

    const QJsonObject status = m_remote.fetchVaultStatus();
    const QJsonObject vault = status.value(QStringLiteral("vault")).toObject();
    if (vault.value(QStringLiteral("state")).toString() != QLatin1String("migrating"))
        throw SyncError(QStringLiteral("No migration in progress."));

    QByteArray dek;
    const auto existing = m_keyStore.load(ownerId);
    if (existing && E2eeStateEvaluator::verifyStoredKey(ownerId, vault, *existing)) {
        dek = existing->dekBytes();
    } else {
        dek = unwrapDekWithCredential(ownerId, vault, passphrase, recoveryKey);
        persistUnlockedKey(ownerId, vault, dek);
    }
    const QJsonObject finalized = drainAndFinalizeMigration(ownerId, deviceId, vault, dek, onProgress);
    persistUnlockedKey(ownerId, finalized, dek);
    return finalized;
}

void E2eeVaultManager::abortMigration() {
    requireOwner();
    m_remote.abortMigration();
    m_keyStore.clear();
    m_gate([](TaskStore &s) { E2eeStateEvaluator::clearPin(s); });
}

QJsonObject E2eeVaultManager::unlock(const QString &passphrase, const QString &recoveryKey) {
    const QString ownerId = requireOwner();
    const QJsonObject status = m_remote.fetchVaultStatus();
    const QJsonObject vault = status.value(QStringLiteral("vault")).toObject();
    if (!status.value(QStringLiteral("hasVault")).toBool(false) || vault.isEmpty())
        throw SyncError(QStringLiteral("No encryption vault found for this account."));

    std::optional<E2eePin> pin;
    m_gate([&](TaskStore &s) { pin = E2eeStateEvaluator::loadPin(s, ownerId); });
    if (pin) {
        if (pin->vaultUuid != vault.value(QStringLiteral("vault_uuid")).toString())
            throw SyncError(QStringLiteral("Vault was reset on another device. Confirm the reset first."));
        if (vault.value(QStringLiteral("vault_version")).toInt(0) < pin->vaultVersion
            || vault.value(QStringLiteral("key_version")).toInt(0) < pin->keyVersion) {
            throw SyncError(QStringLiteral("Server vault version rolled back."));
        }
    }
    const QByteArray dek = unwrapDekWithCredential(ownerId, vault, passphrase, recoveryKey);
    persistUnlockedKey(ownerId, vault, dek);
    return vault;
}

QJsonObject E2eeVaultManager::changePassphrase(const QString &currentPassphrase, const QString &newPassphrase) {
    requirePassphraseLength(newPassphrase);
    const QString ownerId = requireOwner();
    const QJsonObject vault = requireActiveVault();
    const QByteArray dek = unwrapDekWithCredential(ownerId, vault, currentPassphrase, {});
    return rewrapPassphrase(ownerId, vault, dek, newPassphrase);
}

QJsonObject E2eeVaultManager::resetPassphraseFromUnlockedDevice(const QString &newPassphrase) {
    requirePassphraseLength(newPassphrase);
    const QString ownerId = requireOwner();
    const QJsonObject vault = requireActiveVault();
    const QByteArray dek = requireVerifiedLocalDek(ownerId, vault);
    return rewrapPassphrase(ownerId, vault, dek, newPassphrase);
}

E2eeVaultManager::VaultWithRecovery E2eeVaultManager::regenerateRecoveryKey() {
    const QString ownerId = requireOwner();
    const QJsonObject vault = requireActiveVault();
    const QByteArray dek = requireVerifiedLocalDek(ownerId, vault);

    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    const int recVersion = vault.value(QStringLiteral("recovery_version")).toInt(1);
    const QByteArray authSalt = E2eeCrypto::decodeBase64Url(vault.value(QStringLiteral("vault_auth_salt")).toString());

    const VaultAuthProof curProof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion);
    const VaultAuthProof nextProof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion + 1);

    const auto generated = E2eeCrypto::generateRecoveryKey();
    const QByteArray newRecSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QString newRecSaltB64 = E2eeCrypto::encodeBase64Url(newRecSalt);
    const QByteArray recKek = E2eeCrypto::deriveRecoveryKek(generated.raw, newRecSalt, ownerId, vaultUuid);
    const QByteArray recAad =
        E2eeCrypto::buildRecoveryWrapAad(ownerId, vaultUuid, keyVersion, recVersion + 1, newRecSaltB64);

    const QJsonObject patch{{QStringLiteral("expected_vault_version"), vaultVersion},
                            {QStringLiteral("auth_proof"), curProof.proofBase64Url},
                            {QStringLiteral("next_auth_hash"), nextProof.hashHex},
                            {QStringLiteral("recovery_salt"), newRecSaltB64},
                            {QStringLiteral("wrapped_dek_recovery"), E2eeCrypto::wrapDek(dek, recKek, recAad)}};
    const QJsonObject updated = m_remote.patchVault(patch);
    persistUnlockedKey(ownerId, updated, dek);
    return {updated, generated.formatted};
}

QString E2eeVaultManager::exportMcpKeyJson() {
    const QString ownerId = requireOwner();
    const QJsonObject vault = requireActiveVault();
    const auto stored = m_keyStore.load(ownerId);
    if (!stored || !E2eeStateEvaluator::verifyStoredKey(ownerId, vault, *stored))
        throw SyncError(QStringLiteral("Unlock your encryption vault first."));
    const QJsonObject out{{QStringLiteral("format"), QStringLiteral("gsd-e2ee-mcp-key-v1")},
                          {QStringLiteral("ownerId"), ownerId},
                          {QStringLiteral("vaultUuid"), vault.value(QStringLiteral("vault_uuid")).toString()},
                          {QStringLiteral("keyVersion"), vault.value(QStringLiteral("key_version")).toInt(1)},
                          {QStringLiteral("dekBase64Url"), stored->dekBase64Url}};
    return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Indented));
}

E2eeVaultManager::VaultWithRecovery E2eeVaultManager::rotateDek(const QString &newPassphrase,
                                                                bool revokeOtherSessions,
                                                                const ProgressCallback &onProgress) {
    requirePassphraseLength(newPassphrase);
    const QString ownerId = requireOwner();
    QString deviceId;
    m_gate([&](TaskStore &s) { deviceId = s.deviceId(); });

    const QJsonObject vault = requireActiveVault();
    const QByteArray oldDek = requireVerifiedLocalDek(ownerId, vault);

    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    const int passVersion = vault.value(QStringLiteral("passphrase_version")).toInt(1);
    const int recVersion = vault.value(QStringLiteral("recovery_version")).toInt(1);

    const int pendingKeyVer = keyVersion + 1;
    const int pendingPassVer = passVersion + 1;
    const int pendingRecVer = recVersion + 1;

    const QByteArray newDek = E2eeCrypto::randomBytes(E2eeConstants::dekBytes);
    const auto generatedRec = E2eeCrypto::generateRecoveryKey();
    const QByteArray newKdfSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QByteArray newRecSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QByteArray newAuthSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QString newKdfSaltB64 = E2eeCrypto::encodeBase64Url(newKdfSalt);
    const QString newRecSaltB64 = E2eeCrypto::encodeBase64Url(newRecSalt);
    const QString newAuthSaltB64 = E2eeCrypto::encodeBase64Url(newAuthSalt);

    const QByteArray oldAuthSalt = E2eeCrypto::decodeBase64Url(vault.value(QStringLiteral("vault_auth_salt")).toString());
    const VaultAuthProof oldCurProof =
        E2eeCrypto::deriveVaultAuthProof(oldDek, oldAuthSalt, ownerId, vaultUuid, keyVersion, vaultVersion);
    const VaultAuthProof oldNextProof =
        E2eeCrypto::deriveVaultAuthProof(oldDek, oldAuthSalt, ownerId, vaultUuid, keyVersion, vaultVersion + 1);
    const VaultAuthProof pendingProof =
        E2eeCrypto::deriveVaultAuthProof(newDek, newAuthSalt, ownerId, vaultUuid, pendingKeyVer, vaultVersion + 1);
    const VaultAuthProof postFinalizeProof =
        E2eeCrypto::deriveVaultAuthProof(newDek, newAuthSalt, ownerId, vaultUuid, pendingKeyVer, vaultVersion + 2);

    const QByteArray passKek =
        E2eeCrypto::derivePassphraseKek(newPassphrase, newKdfSalt, E2eeConstants::pbkdf2DefaultIterations);
    const QByteArray recKek = E2eeCrypto::deriveRecoveryKek(generatedRec.raw, newRecSalt, ownerId, vaultUuid);
    const QByteArray passAad = E2eeCrypto::buildPassphraseWrapAad(
        ownerId, vaultUuid, pendingKeyVer, pendingPassVer, QStringLiteral("pbkdf2-sha256"),
        E2eeConstants::pbkdf2DefaultIterations, newKdfSaltB64);
    const QByteArray recAad =
        E2eeCrypto::buildRecoveryWrapAad(ownerId, vaultUuid, pendingKeyVer, pendingRecVer, newRecSaltB64);

    const QJsonObject startReq{
        {QStringLiteral("expected_vault_version"), vaultVersion},
        {QStringLiteral("auth_proof"), oldCurProof.proofBase64Url},
        {QStringLiteral("next_auth_hash"), oldNextProof.hashHex},
        {QStringLiteral("pending_key_version"), pendingKeyVer},
        {QStringLiteral("pending_passphrase_version"), pendingPassVer},
        {QStringLiteral("pending_recovery_version"), pendingRecVer},
        {QStringLiteral("pending_kdf"), QStringLiteral("pbkdf2-sha256")},
        {QStringLiteral("pending_kdf_params"), QJsonObject{{QStringLiteral("iterations"), E2eeConstants::pbkdf2DefaultIterations}}},
        {QStringLiteral("pending_kdf_salt"), newKdfSaltB64},
        {QStringLiteral("pending_recovery_salt"), newRecSaltB64},
        {QStringLiteral("pending_vault_auth_salt"), newAuthSaltB64},
        {QStringLiteral("pending_wrapped_dek_passphrase"), E2eeCrypto::wrapDek(newDek, passKek, passAad)},
        {QStringLiteral("pending_wrapped_dek_recovery"), E2eeCrypto::wrapDek(newDek, recKek, recAad)},
        {QStringLiteral("pending_vault_auth_hash"), pendingProof.hashHex},
        {QStringLiteral("device_id"), deviceId},
    };

    const QJsonObject started = m_remote.startRotation(startReq);
    QJsonObject finalVault = started.value(QStringLiteral("vault")).toObject();

    if (started.value(QStringLiteral("state")).toString() == QLatin1String("rotating")) {
        const int total = started.value(QStringLiteral("remaining")).toInt(0);
        int completed = 0;
        while (true) {
            const QJsonObject page = m_remote.fetchRotationSource(50);
            const QJsonArray items = page.value(QStringLiteral("items")).toArray();
            if (items.isEmpty())
                break;
            QJsonArray batch;
            for (const QJsonValue &val : items) {
                const QJsonObject row = val.toObject();
                const QString taskId = row.value(QStringLiteral("task_id")).toString();
                const QString clientUpdatedAt = row.value(QStringLiteral("client_updated_at")).toString();
                const int rowEncVer = row.value(QStringLiteral("enc_version")).toInt(E2eeConstants::envelopeVersion);
                const int rowKeyVer = row.value(QStringLiteral("key_version")).toInt(keyVersion);
                const QString rowCt = row.value(QStringLiteral("ciphertext")).toString();

                const TaskAadMeta metaOld{ownerId, taskId, clientUpdatedAt, rowEncVer, rowKeyVer};
                const QByteArray plainJson = E2eeCrypto::decryptTaskPayload(oldDek, metaOld, rowCt);
                const TaskAadMeta metaNew{ownerId, taskId, clientUpdatedAt, E2eeConstants::envelopeVersion, pendingKeyVer};
                const QString newCt = E2eeCrypto::encryptTaskPayload(newDek, metaNew, plainJson);
                batch << QJsonObject{{QStringLiteral("task_id"), taskId},
                                     {QStringLiteral("expected_version"), clientUpdatedAt},
                                     {QStringLiteral("key_version"), pendingKeyVer},
                                     {QStringLiteral("ciphertext"), newCt}};
            }
            m_remote.uploadRotationBatch({{QStringLiteral("device_id"), deviceId}, {QStringLiteral("items"), batch}});
            completed += static_cast<int>(batch.size());
            if (onProgress)
                onProgress({completed, std::max(total, completed)});
        }
        const QJsonObject finReq{
            {QStringLiteral("expected_vault_version"), finalVault.value(QStringLiteral("vault_version")).toInt(vaultVersion + 1)},
            {QStringLiteral("pending_auth_proof"), pendingProof.proofBase64Url},
            {QStringLiteral("next_new_auth_hash"), postFinalizeProof.hashHex},
        };
        finalVault = m_remote.finalizeRotation(finReq);
    }

    persistUnlockedKey(ownerId, finalVault, newDek);
    if (revokeOtherSessions) {
        const QString freshToken = m_remote.revokeOtherSessions();
        if (!freshToken.isEmpty() && m_onNewToken)
            m_onNewToken(freshToken);
    }
    return {finalVault, generatedRec.formatted};
}

QJsonObject E2eeVaultManager::abortRotation() {
    const QString ownerId = requireOwner();
    const QJsonObject status = m_remote.fetchVaultStatus();
    const QJsonObject vault = status.value(QStringLiteral("vault")).toObject();
    if (vault.value(QStringLiteral("state")).toString() != QLatin1String("rotating"))
        throw SyncError(QStringLiteral("No key rotation in progress."));
    const QByteArray dek = requireVerifiedLocalDek(ownerId, vault);

    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    const QByteArray authSalt = E2eeCrypto::decodeBase64Url(vault.value(QStringLiteral("vault_auth_salt")).toString());

    const VaultAuthProof curProof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion);
    const VaultAuthProof nextProof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion + 1);

    const QJsonObject aborted = m_remote.abortRotation({{QStringLiteral("expected_vault_version"), vaultVersion},
                                                        {QStringLiteral("auth_proof"), curProof.proofBase64Url},
                                                        {QStringLiteral("next_auth_hash"), nextProof.hashHex}});
    persistUnlockedKey(ownerId, aborted, dek);
    return aborted;
}

E2eeVaultManager::VaultWithRecovery E2eeVaultManager::resetVault(const QString &newPassphrase) {
    requirePassphraseLength(newPassphrase);
    const QString ownerId = requireOwner();

    const QByteArray dek = E2eeCrypto::randomBytes(E2eeConstants::dekBytes);
    const auto generatedRec = E2eeCrypto::generateRecoveryKey();
    const QString vaultUuid = QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
    const QByteArray kdfSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QByteArray recSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QByteArray authSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QString kdfSaltB64 = E2eeCrypto::encodeBase64Url(kdfSalt);
    const QString recSaltB64 = E2eeCrypto::encodeBase64Url(recSalt);
    const QString authSaltB64 = E2eeCrypto::encodeBase64Url(authSalt);

    const QByteArray passKek =
        E2eeCrypto::derivePassphraseKek(newPassphrase, kdfSalt, E2eeConstants::pbkdf2DefaultIterations);
    const QByteArray recKek = E2eeCrypto::deriveRecoveryKek(generatedRec.raw, recSalt, ownerId, vaultUuid);
    const QByteArray passAad = E2eeCrypto::buildPassphraseWrapAad(
        ownerId, vaultUuid, 1, 1, QStringLiteral("pbkdf2-sha256"), E2eeConstants::pbkdf2DefaultIterations, kdfSaltB64);
    const QByteArray recAad = E2eeCrypto::buildRecoveryWrapAad(ownerId, vaultUuid, 1, 1, recSaltB64);
    const VaultAuthProof authProof = E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, 1, 1);

    const QJsonObject payload{
        {QStringLiteral("vault_uuid"), vaultUuid},
        {QStringLiteral("kdf"), QStringLiteral("pbkdf2-sha256")},
        {QStringLiteral("kdf_params"), QJsonObject{{QStringLiteral("iterations"), E2eeConstants::pbkdf2DefaultIterations}}},
        {QStringLiteral("kdf_salt"), kdfSaltB64},
        {QStringLiteral("recovery_salt"), recSaltB64},
        {QStringLiteral("vault_auth_salt"), authSaltB64},
        {QStringLiteral("wrapped_dek_passphrase"), E2eeCrypto::wrapDek(dek, passKek, passAad)},
        {QStringLiteral("wrapped_dek_recovery"), E2eeCrypto::wrapDek(dek, recKek, recAad)},
        {QStringLiteral("vault_auth_hash"), authProof.hashHex},
    };
    const QJsonObject fresh = m_remote.resetVault({{QStringLiteral("confirm"), QStringLiteral("RESET_VAULT")},
                                                   {QStringLiteral("vault"), payload}});
    persistUnlockedKey(ownerId, fresh, dek);
    return {fresh, generatedRec.formatted};
}

QJsonObject E2eeVaultManager::acknowledgeVaultChanged(const QString &passphrase, const QString &recoveryKey) {
    const QString ownerId = requireOwner();
    const QJsonObject status = m_remote.fetchVaultStatus();
    const QJsonObject vault = status.value(QStringLiteral("vault")).toObject();
    if (!status.value(QStringLiteral("hasVault")).toBool(false) || vault.isEmpty())
        throw SyncError(QStringLiteral("No encryption vault found on server."));
    const QByteArray dek = unwrapDekWithCredential(ownerId, vault, passphrase, recoveryKey);
    persistUnlockedKey(ownerId, vault, dek);
    return vault;
}

QByteArray E2eeVaultManager::unwrapDekWithCredential(const QString &ownerId, const QJsonObject &vault,
                                                     const QString &passphrase, const QString &recoveryKey) {
    const QString kdf = vault.value(QStringLiteral("kdf")).toString();
    const int iterations =
        vault.value(QStringLiteral("kdf_params")).toObject().value(QStringLiteral("iterations")).toInt(0);
    E2eeCrypto::validateKdfParams(kdf, iterations);

    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);

    QByteArray dek;
    if (!passphrase.isEmpty()) {
        const QString kdfSaltB64 = vault.value(QStringLiteral("kdf_salt")).toString();
        const QByteArray salt = E2eeCrypto::decodeBase64Url(kdfSaltB64);
        const QByteArray kek = E2eeCrypto::derivePassphraseKek(passphrase, salt, iterations);
        const QByteArray aad = E2eeCrypto::buildPassphraseWrapAad(
            ownerId, vaultUuid, keyVersion, vault.value(QStringLiteral("passphrase_version")).toInt(1),
            kdf, iterations, kdfSaltB64);
        dek = E2eeCrypto::unwrapDek(vault.value(QStringLiteral("wrapped_dek_passphrase")).toString(), kek, aad);
    } else if (!recoveryKey.isEmpty()) {
        const QByteArray rawRec = E2eeCrypto::parseRecoveryKey(recoveryKey);
        const QString recSaltB64 = vault.value(QStringLiteral("recovery_salt")).toString();
        const QByteArray recSalt = E2eeCrypto::decodeBase64Url(recSaltB64);
        const QByteArray kek = E2eeCrypto::deriveRecoveryKek(rawRec, recSalt, ownerId, vaultUuid);
        const QByteArray aad = E2eeCrypto::buildRecoveryWrapAad(
            ownerId, vaultUuid, keyVersion, vault.value(QStringLiteral("recovery_version")).toInt(1), recSaltB64);
        dek = E2eeCrypto::unwrapDek(vault.value(QStringLiteral("wrapped_dek_recovery")).toString(), kek, aad);
    } else {
        throw E2eeDecryptError(QStringLiteral("Enter your encryption passphrase or Recovery Key."));
    }

    const QByteArray authSalt = E2eeCrypto::decodeBase64Url(vault.value(QStringLiteral("vault_auth_salt")).toString());
    const VaultAuthProof proof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion);
    if (!E2eeCrypto::constantTimeEqual(proof.hashHex.toUtf8(),
                                       vault.value(QStringLiteral("vault_auth_hash")).toString().toUtf8())) {
        throw E2eeDecryptError(QStringLiteral("Encryption key does not match this account's vault."));
    }
    return dek;
}

QJsonObject E2eeVaultManager::rewrapPassphrase(const QString &ownerId, const QJsonObject &vault, const QByteArray &dek,
                                               const QString &newPassphrase) {
    const QString vaultUuid = vault.value(QStringLiteral("vault_uuid")).toString();
    const int vaultVersion = vault.value(QStringLiteral("vault_version")).toInt(1);
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    const int passVersion = vault.value(QStringLiteral("passphrase_version")).toInt(1);
    const QByteArray authSalt = E2eeCrypto::decodeBase64Url(vault.value(QStringLiteral("vault_auth_salt")).toString());

    const VaultAuthProof curProof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion);
    const VaultAuthProof nextProof =
        E2eeCrypto::deriveVaultAuthProof(dek, authSalt, ownerId, vaultUuid, keyVersion, vaultVersion + 1);

    const QByteArray newSalt = E2eeCrypto::randomBytes(E2eeConstants::saltBytes);
    const QString newSaltB64 = E2eeCrypto::encodeBase64Url(newSalt);
    const QByteArray newKek =
        E2eeCrypto::derivePassphraseKek(newPassphrase, newSalt, E2eeConstants::pbkdf2DefaultIterations);
    const QByteArray aad = E2eeCrypto::buildPassphraseWrapAad(
        ownerId, vaultUuid, keyVersion, passVersion + 1, QStringLiteral("pbkdf2-sha256"),
        E2eeConstants::pbkdf2DefaultIterations, newSaltB64);

    const QJsonObject patch{
        {QStringLiteral("expected_vault_version"), vaultVersion},
        {QStringLiteral("auth_proof"), curProof.proofBase64Url},
        {QStringLiteral("next_auth_hash"), nextProof.hashHex},
        {QStringLiteral("kdf"), QStringLiteral("pbkdf2-sha256")},
        {QStringLiteral("kdf_params"), QJsonObject{{QStringLiteral("iterations"), E2eeConstants::pbkdf2DefaultIterations}}},
        {QStringLiteral("kdf_salt"), newSaltB64},
        {QStringLiteral("wrapped_dek_passphrase"), E2eeCrypto::wrapDek(dek, newKek, aad)},
    };
    const QJsonObject updated = m_remote.patchVault(patch);
    persistUnlockedKey(ownerId, updated, dek);
    return updated;
}

QJsonObject E2eeVaultManager::drainAndFinalizeMigration(const QString &ownerId, const QString &deviceId,
                                                        const QJsonObject &vault, const QByteArray &dek,
                                                        const ProgressCallback &onProgress) {
    const int keyVersion = vault.value(QStringLiteral("key_version")).toInt(1);
    int completed = 0;
    int total = 0;
    for (int page = 1;; ++page) {
        const TaskListPage src = m_remote.fetchMigrationSource(page, 50);
        total = src.totalItems;
        if (!src.items.isEmpty()) {
            QJsonArray batch;
            for (QJsonObject rec : src.items) {
                if (rec.value(QStringLiteral("owner")).toString().isEmpty())
                    rec[QStringLiteral("owner")] = ownerId;
                if (rec.value(QStringLiteral("client_updated_at")).toString().isEmpty()) {
                    const QString updated = rec.value(QStringLiteral("updated")).toString();
                    rec[QStringLiteral("client_updated_at")] =
                        updated.isEmpty() ? PbDates::formatWire(m_clock()) : updated;
                }
                if (rec.value(QStringLiteral("device_id")).toString().isEmpty())
                    rec[QStringLiteral("device_id")] = deviceId;
                const QJsonObject enc = E2eeWireMapper::encrypt(rec, dek, keyVersion);
                batch << QJsonObject{{QStringLiteral("task_id"), enc.value(QStringLiteral("task_id"))},
                                     {QStringLiteral("client_updated_at"), enc.value(QStringLiteral("client_updated_at"))},
                                     {QStringLiteral("device_id"), enc.value(QStringLiteral("device_id"))},
                                     {QStringLiteral("enc_version"), enc.value(QStringLiteral("enc_version"))},
                                     {QStringLiteral("key_version"), enc.value(QStringLiteral("key_version"))},
                                     {QStringLiteral("ciphertext"), enc.value(QStringLiteral("ciphertext"))}};
            }
            m_remote.uploadMigrationBatch({{QStringLiteral("device_id"), deviceId}, {QStringLiteral("items"), batch}});
            completed += static_cast<int>(batch.size());
            if (onProgress)
                onProgress({completed, std::max(total, completed)});
        }
        if (page >= src.totalPages || src.items.isEmpty())
            break;
    }
    const QJsonObject fin = m_remote.finalizeMigration();
    const QJsonObject updatedVault = fin.value(QStringLiteral("vault")).toObject();
    if (!updatedVault.isEmpty())
        return updatedVault;
    const QJsonObject refreshed = m_remote.fetchVaultStatus().value(QStringLiteral("vault")).toObject();
    if (refreshed.isEmpty())
        throw SyncError(QStringLiteral("Migration finalized but vault could not be reloaded."));
    return refreshed;
}
