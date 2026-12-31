#include "e2eecrypto.h"

#include "wire.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace E2eeCrypto {

namespace {

constexpr char kCrockford[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr char kChecksumDomain[] = "gsd:rk-chk:v1|";

int crockfordValue(QChar ch) {
    const ushort u = ch.unicode();
    if (u >= '0' && u <= '9')
        return u - '0';
    if (u == 'O')
        return 0;
    if (u == 'I' || u == 'L')
        return 1;
    if (u >= 'A' && u <= 'Z') {
        for (int i = 10; i < 32; ++i) {
            if (static_cast<ushort>(kCrockford[i]) == u)
                return i;
        }
    }
    return -1;
}

QByteArray hmacSha256(const QByteArray &key, const QByteArray &data) {
    unsigned int outLen = 0;
    QByteArray out(32, Qt::Uninitialized);
    if (!HMAC(EVP_sha256(),
              key.isEmpty() ? "" : key.constData(),
              static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char *>(data.constData()),
              static_cast<size_t>(data.size()),
              reinterpret_cast<unsigned char *>(out.data()),
              &outLen)
        || outLen != 32) {
        throw E2eeCryptoError(QStringLiteral("HMAC-SHA256 failed"));
    }
    return out;
}

struct EvpCipherCtxDeleter {
    void operator()(EVP_CIPHER_CTX *ctx) const { EVP_CIPHER_CTX_free(ctx); }
};
using UniqueCipherCtx = std::unique_ptr<EVP_CIPHER_CTX, EvpCipherCtxDeleter>;

QByteArray aesGcmEncrypt(const QByteArray &key, const QByteArray &iv, const QByteArray &aad,
                         const QByteArray &plaintext) {
    UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
    if (!ctx)
        throw E2eeCryptoError(QStringLiteral("Failed to allocate cipher context"));

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1
        || EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr,
                              reinterpret_cast<const unsigned char *>(key.constData()),
                              reinterpret_cast<const unsigned char *>(iv.constData())) != 1) {
        throw E2eeCryptoError(QStringLiteral("AES-256-GCM init failed"));
    }

    int len = 0;
    if (!aad.isEmpty()
        && EVP_EncryptUpdate(ctx.get(), nullptr, &len,
                             reinterpret_cast<const unsigned char *>(aad.constData()),
                             static_cast<int>(aad.size())) != 1) {
        throw E2eeCryptoError(QStringLiteral("AES-256-GCM AAD failed"));
    }

    QByteArray out(plaintext.size() + E2eeConstants::tagBytes, Qt::Uninitialized);
    int outLen = 0;
    if (!plaintext.isEmpty()) {
        if (EVP_EncryptUpdate(ctx.get(),
                              reinterpret_cast<unsigned char *>(out.data()),
                              &outLen,
                              reinterpret_cast<const unsigned char *>(plaintext.constData()),
                              static_cast<int>(plaintext.size())) != 1) {
            throw E2eeCryptoError(QStringLiteral("AES-256-GCM encrypt failed"));
        }
    }
    int finalLen = 0;
    if (EVP_EncryptFinal_ex(ctx.get(),
                            reinterpret_cast<unsigned char *>(out.data()) + outLen,
                            &finalLen) != 1) {
        throw E2eeCryptoError(QStringLiteral("AES-256-GCM final failed"));
    }
    const int ctLen = outLen + finalLen;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, E2eeConstants::tagBytes,
                            reinterpret_cast<unsigned char *>(out.data()) + ctLen) != 1) {
        throw E2eeCryptoError(QStringLiteral("AES-256-GCM tag extraction failed"));
    }
    out.resize(ctLen + E2eeConstants::tagBytes);
    return out;
}

QByteArray aesGcmDecrypt(const QByteArray &key, const QByteArray &iv, const QByteArray &aad,
                         const QByteArray &ctAndTag) {
    if (ctAndTag.size() < E2eeConstants::tagBytes)
        throw E2eeDecryptError(QStringLiteral("Ciphertext shorter than GCM tag"));
    const int ctLen = static_cast<int>(ctAndTag.size()) - E2eeConstants::tagBytes;

    UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
    if (!ctx)
        throw E2eeDecryptError(QStringLiteral("Failed to allocate cipher context"));

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1
        || EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1
        || EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr,
                              reinterpret_cast<const unsigned char *>(key.constData()),
                              reinterpret_cast<const unsigned char *>(iv.constData())) != 1) {
        throw E2eeDecryptError(QStringLiteral("AES-256-GCM decrypt init failed"));
    }

    int len = 0;
    if (!aad.isEmpty()
        && EVP_DecryptUpdate(ctx.get(), nullptr, &len,
                             reinterpret_cast<const unsigned char *>(aad.constData()),
                             static_cast<int>(aad.size())) != 1) {
        throw E2eeDecryptError(QStringLiteral("AES-256-GCM AAD failed"));
    }

    QByteArray plain(ctLen, Qt::Uninitialized);
    int outLen = 0;
    if (ctLen > 0) {
        if (EVP_DecryptUpdate(ctx.get(),
                              reinterpret_cast<unsigned char *>(plain.data()),
                              &outLen,
                              reinterpret_cast<const unsigned char *>(ctAndTag.constData()),
                              ctLen) != 1) {
            throw E2eeDecryptError(QStringLiteral("AES-256-GCM decrypt update failed"));
        }
    }

    std::array<unsigned char, E2eeConstants::tagBytes> tagBuf{};
    std::memcpy(tagBuf.data(), ctAndTag.constData() + ctLen, E2eeConstants::tagBytes);
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, E2eeConstants::tagBytes, tagBuf.data()) != 1) {
        throw E2eeDecryptError(QStringLiteral("AES-256-GCM tag set failed"));
    }

    int finalLen = 0;
    if (EVP_DecryptFinal_ex(ctx.get(),
                            reinterpret_cast<unsigned char *>(plain.data()) + outLen,
                            &finalLen) != 1) {
        throw E2eeDecryptError(QStringLiteral("AES-256-GCM authentication failed"));
    }
    plain.resize(outLen + finalLen);
    return plain;
}

} // namespace

QByteArray randomBytes(int count) {
    if (count < 0)
        throw E2eeCryptoError(QStringLiteral("Negative random byte count"));
    QByteArray out(count, Qt::Uninitialized);
    if (count > 0 && RAND_bytes(reinterpret_cast<unsigned char *>(out.data()), count) != 1)
        throw E2eeCryptoError(QStringLiteral("CSPRNG failed"));
    return out;
}

QString encodeBase64Url(const QByteArray &data) {
    return QString::fromLatin1(data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray decodeBase64Url(const QString &encoded) {
    if (encoded.isEmpty() || (encoded.size() % 4 == 1))
        throw E2eeCryptoError(QStringLiteral("Malformed base64url length"));
    for (QChar ch : encoded) {
        const ushort u = ch.unicode();
        const bool ok = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')
                        || u == '-' || u == '_';
        if (!ok)
            throw E2eeCryptoError(QStringLiteral("Malformed base64url character"));
    }
    const QByteArray decoded = QByteArray::fromBase64(encoded.toLatin1(), QByteArray::Base64UrlEncoding);
    if (encodeBase64Url(decoded) != encoded)
        throw E2eeCryptoError(QStringLiteral("Non-canonical base64url encoding"));
    return decoded;
}

bool constantTimeEqual(const QByteArray &a, const QByteArray &b) {
    if (a.size() != b.size())
        return false;
    if (a.isEmpty())
        return true;
    return CRYPTO_memcmp(a.constData(), b.constData(), static_cast<size_t>(a.size())) == 0;
}

QByteArray sha256(const QByteArray &data) {
    QByteArray out(32, Qt::Uninitialized);
    unsigned int outLen = 0;
    if (EVP_Digest(data.constData(), static_cast<size_t>(data.size()),
                   reinterpret_cast<unsigned char *>(out.data()), &outLen, EVP_sha256(), nullptr) != 1
        || outLen != 32) {
        throw E2eeCryptoError(QStringLiteral("SHA-256 digest failed"));
    }
    return out;
}

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(sha256(data).toHex());
}

QByteArray encodeLP(const QStringList &fields) {
    QByteArray out;
    for (const QString &field : fields) {
        const QByteArray utf8 = field.toUtf8();
        const uint32_t len = static_cast<uint32_t>(utf8.size());
        char prefix[4];
        prefix[0] = static_cast<char>((len >> 24) & 0xFF);
        prefix[1] = static_cast<char>((len >> 16) & 0xFF);
        prefix[2] = static_cast<char>((len >> 8) & 0xFF);
        prefix[3] = static_cast<char>(len & 0xFF);
        out.append(prefix, 4);
        out.append(utf8);
    }
    return out;
}

QByteArray padPlaintext(const QByteArray &plain) {
    const int len = static_cast<int>(plain.size());
    if (len < E2eeConstants::minPlaintextBytes || len > E2eeConstants::maxPlaintextBytes)
        throw E2eeCryptoError(QStringLiteral("Plaintext length out of bounds"));
    const int rawTotal = 4 + len;
    const int bucket = rawTotal <= E2eeConstants::smallBucketThreshold ? E2eeConstants::minBucketBytes
                                                                       : E2eeConstants::largeBucketBytes;
    const int paddedLen = ((rawTotal + bucket - 1) / bucket) * bucket;
    QByteArray out(paddedLen, '\0');
    const uint32_t ulen = static_cast<uint32_t>(len);
    out[0] = static_cast<char>((ulen >> 24) & 0xFF);
    out[1] = static_cast<char>((ulen >> 16) & 0xFF);
    out[2] = static_cast<char>((ulen >> 8) & 0xFF);
    out[3] = static_cast<char>(ulen & 0xFF);
    std::memcpy(out.data() + 4, plain.constData(), static_cast<size_t>(len));
    return out;
}

QByteArray unpadPlaintext(const QByteArray &padded) {
    if (padded.size() < E2eeConstants::minBucketBytes)
        throw E2eeDecryptError(QStringLiteral("Padded buffer shorter than minimum bucket"));
    const auto *b = reinterpret_cast<const unsigned char *>(padded.constData());
    const uint32_t ulen = (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16)
                          | (static_cast<uint32_t>(b[2]) << 8) | static_cast<uint32_t>(b[3]);
    const int len = static_cast<int>(ulen);
    if (ulen > static_cast<uint32_t>(padded.size() - 4)
        || len < E2eeConstants::minPlaintextBytes
        || len > E2eeConstants::maxPlaintextBytes) {
        throw E2eeDecryptError(QStringLiteral("Invalid padded plaintext length"));
    }
    for (qsizetype i = 4 + len; i < padded.size(); ++i) {
        if (padded[i] != '\0')
            throw E2eeDecryptError(QStringLiteral("Non-zero trailing padding byte"));
    }
    return padded.mid(4, len);
}

QByteArray hkdfSha256(const QByteArray &ikm, const QByteArray &salt, const QByteArray &info, int length) {
    if (length <= 0 || length > 255 * 32)
        throw E2eeCryptoError(QStringLiteral("Invalid HKDF output length"));
    const QByteArray effectiveSalt = salt.isEmpty() ? QByteArray(32, '\0') : salt;
    const QByteArray prk = hmacSha256(effectiveSalt, ikm);
    QByteArray okm;
    okm.reserve(length);
    QByteArray prev;
    for (int counter = 1; okm.size() < length; ++counter) {
        QByteArray blockInput;
        blockInput.reserve(prev.size() + info.size() + 1);
        blockInput.append(prev);
        blockInput.append(info);
        blockInput.append(static_cast<char>(counter));
        prev = hmacSha256(prk, blockInput);
        okm.append(prev);
    }
    okm.truncate(length);
    return okm;
}

void validateKdfParams(const QString &kdf, int iterations) {
    if (kdf != QLatin1String("pbkdf2-sha256"))
        throw E2eeUnsupportedKdfError(QStringLiteral("Unsupported KDF: %1").arg(kdf));
    if (iterations < E2eeConstants::pbkdf2MinIterations || iterations > E2eeConstants::pbkdf2MaxIterations)
        throw E2eeUnsupportedKdfError(QStringLiteral("PBKDF2 iteration count out of allowed bounds"));
}

QByteArray derivePassphraseKek(const QString &passphrase, const QByteArray &salt, int iterations) {
    validateKdfParams(QStringLiteral("pbkdf2-sha256"), iterations);
    if (salt.size() != E2eeConstants::saltBytes)
        throw E2eeUnsupportedKdfError(QStringLiteral("KDF salt must be 32 bytes"));
    const QByteArray nfcUtf8 = passphrase.normalized(QString::NormalizationForm_C).toUtf8();
    QByteArray derived(E2eeConstants::kekBytes, Qt::Uninitialized);
    if (PKCS5_PBKDF2_HMAC(nfcUtf8.constData(), static_cast<int>(nfcUtf8.size()),
                          reinterpret_cast<const unsigned char *>(salt.constData()),
                          static_cast<int>(salt.size()),
                          iterations, EVP_sha256(),
                          E2eeConstants::kekBytes,
                          reinterpret_cast<unsigned char *>(derived.data())) != 1) {
        throw E2eeCryptoError(QStringLiteral("PBKDF2-HMAC-SHA256 failed"));
    }
    return derived;
}

QByteArray deriveRecoveryKek(const QByteArray &recoveryKey, const QByteArray &recoverySalt,
                             const QString &userId, const QString &vaultUuid) {
    if (recoveryKey.size() != E2eeConstants::recoveryKeyBytes)
        throw E2eeCryptoError(QStringLiteral("Recovery key must be 32 bytes"));
    if (recoverySalt.size() != E2eeConstants::saltBytes)
        throw E2eeCryptoError(QStringLiteral("Recovery salt must be 32 bytes"));
    return hkdfSha256(recoveryKey, recoverySalt,
                      encodeLP({QStringLiteral("gsd:recovery-kek:v1"), userId, vaultUuid}),
                      E2eeConstants::kekBytes);
}

VaultAuthProof deriveVaultAuthProof(const QByteArray &dek, const QByteArray &vaultAuthSalt,
                                    const QString &userId, const QString &vaultUuid,
                                    int keyVersion, int vaultVersion) {
    const QByteArray info = encodeLP({QStringLiteral("gsd:vault-auth:v1"), userId, vaultUuid,
                                      QString::number(keyVersion), QString::number(vaultVersion)});
    const QByteArray derived = hkdfSha256(dek, vaultAuthSalt, info, 32);
    const QString proofB64 = encodeBase64Url(derived);
    return {proofB64, sha256Hex(proofB64.toUtf8())};
}

QByteArray buildPassphraseWrapAad(const QString &userId, const QString &vaultUuid, int keyVersion,
                                  int passphraseVersion, const QString &kdf, int iterations,
                                  const QString &kdfSalt) {
    return encodeLP({QStringLiteral("gsd:dek-wrap:v1"), userId, vaultUuid, QStringLiteral("passphrase"),
                     QString::number(keyVersion), QString::number(passphraseVersion), kdf,
                     QString::number(iterations), kdfSalt});
}

QByteArray buildRecoveryWrapAad(const QString &userId, const QString &vaultUuid, int keyVersion,
                                int recoveryVersion, const QString &recoverySalt) {
    return encodeLP({QStringLiteral("gsd:dek-wrap:v1"), userId, vaultUuid, QStringLiteral("recovery"),
                     QString::number(keyVersion), QString::number(recoveryVersion),
                     QStringLiteral("hkdf-sha256"), recoverySalt});
}

QByteArray buildTaskAad(const TaskAadMeta &meta) {
    return encodeLP({QStringLiteral("gsd:task:v1"), meta.owner, meta.taskId, meta.clientUpdatedAt,
                     QString::number(meta.encVersion), QString::number(meta.keyVersion)});
}

QString wrapDek(const QByteArray &dek, const QByteArray &kek, const QByteArray &aad, const QByteArray &iv) {
    if (dek.size() != E2eeConstants::dekBytes || kek.size() != E2eeConstants::kekBytes)
        throw E2eeCryptoError(QStringLiteral("DEK and KEK must each be 32 bytes"));
    const QByteArray nonce = iv.isEmpty() ? randomBytes(E2eeConstants::ivBytes) : iv;
    if (nonce.size() != E2eeConstants::ivBytes)
        throw E2eeCryptoError(QStringLiteral("IV must be 12 bytes"));
    const QByteArray ctAndTag = aesGcmEncrypt(kek, nonce, aad, dek);
    QByteArray combined;
    combined.reserve(nonce.size() + ctAndTag.size());
    combined.append(nonce);
    combined.append(ctAndTag);
    return encodeBase64Url(combined);
}

QByteArray unwrapDek(const QString &wrapped, const QByteArray &kek, const QByteArray &aad) {
    if (kek.size() != E2eeConstants::kekBytes)
        throw E2eeCryptoError(QStringLiteral("KEK must be 32 bytes"));
    QByteArray raw;
    try {
        raw = decodeBase64Url(wrapped);
    } catch (const E2eeCryptoError &err) {
        throw E2eeDecryptError(QString::fromStdString(err.what()));
    }
    if (raw.size() != E2eeConstants::wrappedDekBytes)
        throw E2eeDecryptError(QStringLiteral("Wrapped DEK must be 60 raw bytes"));
    const QByteArray iv = raw.left(E2eeConstants::ivBytes);
    const QByteArray ctAndTag = raw.mid(E2eeConstants::ivBytes);
    const QByteArray dek = aesGcmDecrypt(kek, iv, aad, ctAndTag);
    if (dek.size() != E2eeConstants::dekBytes)
        throw E2eeDecryptError(QStringLiteral("Invalid unwrapped DEK length"));
    return dek;
}

QString encryptTaskPayload(const QByteArray &dek, const TaskAadMeta &meta, const QByteArray &payloadJson,
                           const QByteArray &recordSalt, const QByteArray &iv) {
    if (dek.size() != E2eeConstants::dekBytes)
        throw E2eeCryptoError(QStringLiteral("DEK must be 32 bytes"));
    const QByteArray rSalt = recordSalt.isEmpty() ? randomBytes(E2eeConstants::recordSaltBytes) : recordSalt;
    const QByteArray nonce = iv.isEmpty() ? randomBytes(E2eeConstants::ivBytes) : iv;
    if (rSalt.size() != E2eeConstants::recordSaltBytes || nonce.size() != E2eeConstants::ivBytes)
        throw E2eeCryptoError(QStringLiteral("Invalid record salt or IV length"));

    const QByteArray cekInfo = encodeLP({QStringLiteral("gsd:task-cek:v1"), meta.owner,
                                         QString::number(meta.keyVersion), QString::number(meta.encVersion)});
    const QByteArray cek = hkdfSha256(dek, rSalt, cekInfo, 32);
    const QByteArray padded = padPlaintext(payloadJson);
    const QByteArray ctAndTag = aesGcmEncrypt(cek, nonce, buildTaskAad(meta), padded);

    QByteArray envelope;
    envelope.reserve(1 + rSalt.size() + nonce.size() + ctAndTag.size());
    envelope.append(static_cast<char>(meta.encVersion));
    envelope.append(rSalt);
    envelope.append(nonce);
    envelope.append(ctAndTag);

    const QString encoded = encodeBase64Url(envelope);
    if (encoded.size() > E2eeConstants::maxCiphertextBase64Length)
        throw E2eeCryptoError(QStringLiteral("Encrypted payload exceeds 2 MB limit"));
    return encoded;
}

QByteArray decryptTaskPayload(const QByteArray &dek, const TaskAadMeta &meta, const QString &ciphertext) {
    if (dek.size() != E2eeConstants::dekBytes)
        throw E2eeCryptoError(QStringLiteral("DEK must be 32 bytes"));
    if (meta.encVersion != E2eeConstants::envelopeVersion)
        throw E2eeDecryptError(QStringLiteral("Unsupported envelope version"));
    if (ciphertext.size() > E2eeConstants::maxCiphertextBase64Length)
        throw E2eeDecryptError(QStringLiteral("Ciphertext exceeds 2 MB limit"));
    QByteArray raw;
    try {
        raw = decodeBase64Url(ciphertext);
    } catch (const E2eeCryptoError &err) {
        throw E2eeDecryptError(QString::fromStdString(err.what()));
    }
    if (raw.size() < E2eeConstants::minCiphertextBytes
        || static_cast<unsigned char>(raw[0]) != static_cast<unsigned char>(meta.encVersion)) {
        throw E2eeDecryptError(QStringLiteral("Unsupported or truncated ciphertext envelope"));
    }
    const int saltEnd = 1 + E2eeConstants::recordSaltBytes;
    const int ivEnd = saltEnd + E2eeConstants::ivBytes;
    const QByteArray rSalt = raw.mid(1, E2eeConstants::recordSaltBytes);
    const QByteArray nonce = raw.mid(saltEnd, E2eeConstants::ivBytes);
    const QByteArray ctAndTag = raw.mid(ivEnd);

    const QByteArray cekInfo = encodeLP({QStringLiteral("gsd:task-cek:v1"), meta.owner,
                                         QString::number(meta.keyVersion), QString::number(meta.encVersion)});
    const QByteArray cek = hkdfSha256(dek, rSalt, cekInfo, 32);
    const QByteArray padded = aesGcmDecrypt(cek, nonce, buildTaskAad(meta), ctAndTag);
    return unpadPlaintext(padded);
}

GeneratedRecoveryKey generateRecoveryKey() {
    const QByteArray raw = randomBytes(E2eeConstants::recoveryKeyBytes);
    return {raw, formatRecoveryKey(raw)};
}

QString formatRecoveryKey(const QByteArray &rawKey) {
    if (rawKey.size() != E2eeConstants::recoveryKeyBytes)
        throw E2eeInvalidRecoveryKeyError(QStringLiteral("Recovery key must be 32 bytes"));
    QByteArray chkInput;
    chkInput.append(kChecksumDomain, static_cast<qsizetype>(std::strlen(kChecksumDomain)));
    chkInput.append(rawKey);
    const QByteArray digest = sha256(chkInput);

    QByteArray bytes35;
    bytes35.reserve(E2eeConstants::recoveryTotalBytes);
    bytes35.append(rawKey);
    bytes35.append(digest.left(E2eeConstants::recoveryChecksumBytes));

    QString raw56;
    raw56.reserve(E2eeConstants::recoveryBase32Length);
    int bitBuf = 0;
    int bits = 0;
    for (unsigned char byte : bytes35) {
        bitBuf = (bitBuf << 8) | static_cast<int>(byte);
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            raw56.append(QLatin1Char(kCrockford[(bitBuf >> bits) & 0x1F]));
        }
    }

    QString formatted = QStringLiteral("GSD1");
    for (int i = 0; i < E2eeConstants::recoveryBase32Length; i += 4) {
        formatted.append(QLatin1Char('-'));
        formatted.append(raw56.mid(i, 4));
    }
    return formatted;
}

QByteArray parseRecoveryKey(const QString &input) {
    QString compact;
    compact.reserve(input.size());
    for (QChar ch : input.toUpper()) {
        if (!ch.isSpace() && ch != QLatin1Char('-'))
            compact.append(ch);
    }
    if (!compact.startsWith(QLatin1String("GSD1")))
        throw E2eeInvalidRecoveryKeyError(QStringLiteral("Recovery key must begin with GSD1"));
    const QString body = compact.mid(4);
    if (body.size() != E2eeConstants::recoveryBase32Length)
        throw E2eeInvalidRecoveryKeyError(QStringLiteral("Recovery key length is invalid"));

    QByteArray bytes35(E2eeConstants::recoveryTotalBytes, Qt::Uninitialized);
    int bitBuf = 0;
    int bits = 0;
    int outIdx = 0;
    for (QChar ch : body) {
        const int val = crockfordValue(ch);
        if (val < 0)
            throw E2eeInvalidRecoveryKeyError(QStringLiteral("Invalid character in recovery key"));
        bitBuf = (bitBuf << 5) | val;
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            bytes35[outIdx++] = static_cast<char>((bitBuf >> bits) & 0xFF);
        }
    }
    const QByteArray rawKey = bytes35.left(E2eeConstants::recoveryKeyBytes);
    const QByteArray givenChk = bytes35.mid(E2eeConstants::recoveryKeyBytes, E2eeConstants::recoveryChecksumBytes);

    QByteArray chkInput;
    chkInput.append(kChecksumDomain, static_cast<qsizetype>(std::strlen(kChecksumDomain)));
    chkInput.append(rawKey);
    const QByteArray expectedChk = sha256(chkInput).left(E2eeConstants::recoveryChecksumBytes);
    if (!constantTimeEqual(givenChk, expectedChk))
        throw E2eeInvalidRecoveryKeyError(QStringLiteral("Recovery key checksum mismatch"));
    return rawKey;
}

} // namespace E2eeCrypto

namespace E2eeWireMapper {

QJsonObject encrypt(const QJsonObject &wireTask, const QByteArray &dek, int keyVersion) {
    QJsonObject payload;
    payload[QStringLiteral("v")] = E2eeConstants::payloadVersion;
    payload[QStringLiteral("title")] = wireTask.value(QStringLiteral("title")).toString();
    payload[QStringLiteral("description")] = wireTask.value(QStringLiteral("description")).toString();
    payload[QStringLiteral("urgent")] = wireTask.value(QStringLiteral("urgent")).toBool();
    payload[QStringLiteral("important")] = wireTask.value(QStringLiteral("important")).toBool();
    payload[QStringLiteral("quadrant")] = wireTask.value(QStringLiteral("quadrant")).toString();
    payload[QStringLiteral("due_date")] = wireTask.value(QStringLiteral("due_date")).toString();
    payload[QStringLiteral("completed")] = wireTask.value(QStringLiteral("completed")).toBool();
    payload[QStringLiteral("completed_at")] = wireTask.value(QStringLiteral("completed_at")).toString();
    payload[QStringLiteral("recurrence")] = wireTask.value(QStringLiteral("recurrence")).toString(QStringLiteral("none"));
    payload[QStringLiteral("tags")] = wireTask.value(QStringLiteral("tags")).toArray();
    payload[QStringLiteral("subtasks")] = wireTask.value(QStringLiteral("subtasks")).toArray();
    payload[QStringLiteral("dependencies")] = wireTask.value(QStringLiteral("dependencies")).toArray();
    payload[QStringLiteral("notification_enabled")] = wireTask.value(QStringLiteral("notification_enabled")).toBool(true);
    payload[QStringLiteral("notification_sent")] = wireTask.value(QStringLiteral("notification_sent")).toBool(false);
    payload[QStringLiteral("notify_before")] = wireTask.value(QStringLiteral("notify_before"));
    payload[QStringLiteral("last_notification_at")] = wireTask.value(QStringLiteral("last_notification_at")).toString();
    payload[QStringLiteral("estimated_minutes")] =
        wireTask.contains(QStringLiteral("estimated_minutes")) ? wireTask.value(QStringLiteral("estimated_minutes"))
                                                               : QJsonValue::Null;
    payload[QStringLiteral("time_spent")] = wireTask.value(QStringLiteral("time_spent")).toInt(0);
    payload[QStringLiteral("time_entries")] = wireTask.value(QStringLiteral("time_entries")).toArray();
    payload[QStringLiteral("snoozed_until")] = wireTask.value(QStringLiteral("snoozed_until")).toString();
    payload[QStringLiteral("saved_at")] = wireTask.value(QStringLiteral("saved_at")).toString();
    payload[QStringLiteral("focus_date")] = wireTask.value(QStringLiteral("focus_date")).toString();
    payload[QStringLiteral("focus_rank")] = wireTask.contains(QStringLiteral("focus_rank"))
                                                ? wireTask.value(QStringLiteral("focus_rank"))
                                                : QJsonValue(0);
    payload[QStringLiteral("client_created_at")] = wireTask.value(QStringLiteral("client_created_at")).toString();

    const QString owner = wireTask.value(QStringLiteral("owner")).toString();
    const QString taskId = wireTask.value(QStringLiteral("task_id")).toString();
    const QString clientUpdatedAt = wireTask.value(QStringLiteral("client_updated_at")).toString();
    const QString deviceId = wireTask.value(QStringLiteral("device_id")).toString();

    const TaskAadMeta meta{owner, taskId, clientUpdatedAt, E2eeConstants::envelopeVersion, keyVersion};
    const QByteArray payloadBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    const QString ct = E2eeCrypto::encryptTaskPayload(dek, meta, payloadBytes);

    return QJsonObject{{QStringLiteral("owner"), owner},
                       {QStringLiteral("task_id"), taskId},
                       {QStringLiteral("client_updated_at"), clientUpdatedAt},
                       {QStringLiteral("device_id"), deviceId},
                       {QStringLiteral("enc_version"), E2eeConstants::envelopeVersion},
                       {QStringLiteral("key_version"), keyVersion},
                       {QStringLiteral("ciphertext"), ct}};
}

QJsonObject decrypt(const QJsonObject &encryptedRecord, const QByteArray &dek) {
    const QString owner = encryptedRecord.value(QStringLiteral("owner")).toString();
    const QString taskId = encryptedRecord.value(QStringLiteral("task_id")).toString();
    const QString clientUpdatedAt = encryptedRecord.value(QStringLiteral("client_updated_at")).toString();
    const int encVersion = encryptedRecord.value(QStringLiteral("enc_version")).toInt(E2eeConstants::envelopeVersion);
    const int keyVersion = encryptedRecord.value(QStringLiteral("key_version")).toInt(1);
    const QString ciphertext = encryptedRecord.value(QStringLiteral("ciphertext")).toString();

    const TaskAadMeta meta{owner, taskId, clientUpdatedAt, encVersion, keyVersion};
    const QByteArray plainBytes = E2eeCrypto::decryptTaskPayload(dek, meta, ciphertext);

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(plainBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject())
        throw E2eeDecryptError(QStringLiteral("Malformed encrypted task JSON payload"));
    const QJsonObject payload = doc.object();
    if (payload.value(QStringLiteral("v")).toInt(0) != E2eeConstants::payloadVersion)
        throw E2eeDecryptError(QStringLiteral("Unsupported encrypted task payload version"));

    // Normalize time_entries (Web/MCP may supply endedAt/notes instead of minutes).
    QJsonArray normalizedEntries;
    for (const QJsonValue &rowVal : payload.value(QStringLiteral("time_entries")).toArray()) {
        const QJsonObject row = rowVal.toObject();
        int minutes = row.value(QStringLiteral("minutes")).toInt(-1);
        if (minutes < 0) {
            const QDateTime start = PbDates::parse(row.value(QStringLiteral("startedAt")).toString());
            const QDateTime end = PbDates::parse(row.value(QStringLiteral("endedAt")).toString());
            if (start.isValid() && end.isValid())
                minutes = static_cast<int>(std::max<qint64>(0, (end.toMSecsSinceEpoch() - start.toMSecsSinceEpoch()) / 60000));
            else
                minutes = 0;
        }
        normalizedEntries << QJsonObject{{QStringLiteral("id"), row.value(QStringLiteral("id")).toString()},
                                         {QStringLiteral("startedAt"), row.value(QStringLiteral("startedAt")).toString()},
                                         {QStringLiteral("minutes"), minutes}};
    }

    QJsonObject wire;
    wire[QStringLiteral("id")] = encryptedRecord.value(QStringLiteral("id")).toString();
    wire[QStringLiteral("task_id")] = taskId;
    wire[QStringLiteral("owner")] = owner;
    wire[QStringLiteral("title")] = payload.value(QStringLiteral("title")).toString();
    wire[QStringLiteral("description")] = payload.value(QStringLiteral("description")).toString();
    wire[QStringLiteral("urgent")] = payload.value(QStringLiteral("urgent")).toBool();
    wire[QStringLiteral("important")] = payload.value(QStringLiteral("important")).toBool();
    wire[QStringLiteral("quadrant")] = payload.value(QStringLiteral("quadrant")).toString();
    wire[QStringLiteral("due_date")] = payload.value(QStringLiteral("due_date")).toString();
    wire[QStringLiteral("completed")] = payload.value(QStringLiteral("completed")).toBool();
    wire[QStringLiteral("completed_at")] = payload.value(QStringLiteral("completed_at")).toString();
    wire[QStringLiteral("recurrence")] = payload.value(QStringLiteral("recurrence")).toString(QStringLiteral("none"));
    wire[QStringLiteral("tags")] = payload.value(QStringLiteral("tags")).toArray();
    wire[QStringLiteral("subtasks")] = payload.value(QStringLiteral("subtasks")).toArray();
    wire[QStringLiteral("dependencies")] = payload.value(QStringLiteral("dependencies")).toArray();
    wire[QStringLiteral("notification_enabled")] = payload.value(QStringLiteral("notification_enabled")).toBool(true);
    wire[QStringLiteral("notification_sent")] = payload.value(QStringLiteral("notification_sent")).toBool(false);
    if (payload.value(QStringLiteral("notify_before")).isDouble())
        wire[QStringLiteral("notify_before")] = payload.value(QStringLiteral("notify_before")).toInt();
    wire[QStringLiteral("last_notification_at")] = payload.value(QStringLiteral("last_notification_at")).toString();
    if (payload.value(QStringLiteral("estimated_minutes")).isDouble())
        wire[QStringLiteral("estimated_minutes")] = payload.value(QStringLiteral("estimated_minutes")).toInt();
    wire[QStringLiteral("time_spent")] = payload.value(QStringLiteral("time_spent")).toInt(0);
    wire[QStringLiteral("time_entries")] = normalizedEntries;
    wire[QStringLiteral("snoozed_until")] = payload.value(QStringLiteral("snoozed_until")).toString();
    wire[QStringLiteral("saved_at")] = payload.value(QStringLiteral("saved_at")).toString();
    wire[QStringLiteral("focus_date")] = payload.value(QStringLiteral("focus_date")).toString();
    wire[QStringLiteral("focus_rank")] = payload.value(QStringLiteral("focus_rank"));
    wire[QStringLiteral("client_updated_at")] = clientUpdatedAt;
    const QString createdAt = payload.value(QStringLiteral("client_created_at")).toString();
    wire[QStringLiteral("client_created_at")] =
        createdAt.isEmpty() ? encryptedRecord.value(QStringLiteral("created")).toString() : createdAt;
    wire[QStringLiteral("device_id")] = encryptedRecord.value(QStringLiteral("device_id")).toString();
    wire[QStringLiteral("created")] = encryptedRecord.value(QStringLiteral("created")).toString();
    wire[QStringLiteral("updated")] = encryptedRecord.value(QStringLiteral("updated")).toString();
    return wire;
}

} // namespace E2eeWireMapper
