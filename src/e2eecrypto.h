#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <stdexcept>

namespace E2eeConstants {
inline constexpr int envelopeVersion = 1;
inline constexpr int payloadVersion = 1;
inline constexpr int dekBytes = 32;
inline constexpr int kekBytes = 32;
inline constexpr int recoveryKeyBytes = 32;
inline constexpr int recoveryChecksumBytes = 3;
inline constexpr int recoveryTotalBytes = 35;
inline constexpr int recoveryBase32Length = 56;
inline constexpr int saltBytes = 32;
inline constexpr int recordSaltBytes = 16;
inline constexpr int ivBytes = 12;
inline constexpr int tagBytes = 16;
inline constexpr int wrappedDekBytes = 60;
inline constexpr int minBucketBytes = 256;
inline constexpr int smallBucketThreshold = 4096;
inline constexpr int largeBucketBytes = 1024;
inline constexpr int minPlaintextBytes = 2;
inline constexpr int maxPlaintextBytes = 1500000;
inline constexpr int minCiphertextBytes = 301;
inline constexpr int maxCiphertextBase64Length = 2097152;
inline constexpr int pbkdf2DefaultIterations = 600000;
inline constexpr int pbkdf2MinIterations = 600000;
inline constexpr int pbkdf2MaxIterations = 5000000;
} // namespace E2eeConstants

struct E2eeCryptoError : std::runtime_error {
    explicit E2eeCryptoError(const QString &what) : std::runtime_error(what.toStdString()) {}
};
struct E2eeUnsupportedKdfError : E2eeCryptoError {
    using E2eeCryptoError::E2eeCryptoError;
};
struct E2eeDecryptError : E2eeCryptoError {
    using E2eeCryptoError::E2eeCryptoError;
};
struct E2eeInvalidRecoveryKeyError : E2eeCryptoError {
    using E2eeCryptoError::E2eeCryptoError;
};

struct TaskAadMeta {
    QString owner;
    QString taskId;
    // Raw unclamped wire `client_updated_at` string.
    QString clientUpdatedAt;
    int encVersion = E2eeConstants::envelopeVersion;
    int keyVersion = 1;
};

struct VaultAuthProof {
    QString proofBase64Url;
    QString hashHex;
};

// Pure OpenSSL + QtCore implementation of the canonical `GSD-E2EE-v1` protocol.
// Pinned byte-for-byte against `tests/fixtures/cross-platform/e2ee-crypto-corpus.json`.
namespace E2eeCrypto {

QByteArray randomBytes(int count);

QString encodeBase64Url(const QByteArray &data);
QByteArray decodeBase64Url(const QString &encoded);

bool constantTimeEqual(const QByteArray &a, const QByteArray &b);
QByteArray sha256(const QByteArray &data);
QString sha256Hex(const QByteArray &data);

// Length-prefixed canonical encoding: 4-byte big-endian UTF-8 byte length + UTF-8 bytes per field.
QByteArray encodeLP(const QStringList &fields);

// Bucketed padding (256B <= 4096B, 1024B > 4096B) with strict zero-byte check on unpad.
QByteArray padPlaintext(const QByteArray &plain);
QByteArray unpadPlaintext(const QByteArray &padded);

// RFC 5869 HKDF-SHA256.
QByteArray hkdfSha256(const QByteArray &ikm, const QByteArray &salt, const QByteArray &info, int length = 32);

void validateKdfParams(const QString &kdf, int iterations);
QByteArray derivePassphraseKek(const QString &passphrase, const QByteArray &salt, int iterations);
QByteArray deriveRecoveryKek(const QByteArray &recoveryKey, const QByteArray &recoverySalt,
                             const QString &userId, const QString &vaultUuid);

VaultAuthProof deriveVaultAuthProof(const QByteArray &dek, const QByteArray &vaultAuthSalt,
                                    const QString &userId, const QString &vaultUuid,
                                    int keyVersion, int vaultVersion);

QByteArray buildPassphraseWrapAad(const QString &userId, const QString &vaultUuid, int keyVersion,
                                  int passphraseVersion, const QString &kdf, int iterations,
                                  const QString &kdfSalt);
QByteArray buildRecoveryWrapAad(const QString &userId, const QString &vaultUuid, int keyVersion,
                                int recoveryVersion, const QString &recoverySalt);
QByteArray buildTaskAad(const TaskAadMeta &meta);

QString wrapDek(const QByteArray &dek, const QByteArray &kek, const QByteArray &aad,
                const QByteArray &iv = {});
QByteArray unwrapDek(const QString &wrapped, const QByteArray &kek, const QByteArray &aad);

QString encryptTaskPayload(const QByteArray &dek, const TaskAadMeta &meta, const QByteArray &payloadJson,
                           const QByteArray &recordSalt = {}, const QByteArray &iv = {});
QByteArray decryptTaskPayload(const QByteArray &dek, const TaskAadMeta &meta, const QString &ciphertext);

struct GeneratedRecoveryKey {
    QByteArray raw;
    QString formatted;
};
GeneratedRecoveryKey generateRecoveryKey();
QString formatRecoveryKey(const QByteArray &rawKey);
QByteArray parseRecoveryKey(const QString &input);

} // namespace E2eeCrypto

// Canonical `v: 1` encrypted task payload <-> wire JSON record mapping.
namespace E2eeWireMapper {

// Callers MUST apply any +1ms `RemoteStamp::guardedVersion` bump to `wire["client_updated_at"]`
// BEFORE calling encrypt() so the AAD matches the wire column.
QJsonObject encrypt(const QJsonObject &wireTask, const QByteArray &dek, int keyVersion);

// Decrypts an `encrypted_tasks` record back to a `WireMapper::pull`-compatible task JSON object.
// Uses the raw wire `client_updated_at` in AAD before any clock-skew clamping.
QJsonObject decrypt(const QJsonObject &encryptedRecord, const QByteArray &dek);

} // namespace E2eeWireMapper
