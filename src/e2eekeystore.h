#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <optional>

struct StoredE2eeKey {
    QString ownerId;
    QString vaultUuid;
    int keyVersion = 1;
    QString dekBase64Url;

    QByteArray dekBytes() const;
    QJsonObject toJson() const;
    static std::optional<StoredE2eeKey> fromJson(const QJsonObject &obj);
};

struct E2eePin {
    QString ownerId;
    QString vaultUuid;
    int vaultVersion = 1;
    int keyVersion = 1;

    QJsonObject toJson() const;
    static std::optional<E2eePin> fromJson(const QJsonObject &obj);
};

class E2eeKeyStore {
public:
    virtual ~E2eeKeyStore() = default;
    virtual std::optional<StoredE2eeKey> load(const QString &ownerId) = 0;
    virtual bool save(const StoredE2eeKey &key) = 0;
    virtual void clear() = 0;
};

class MemoryE2eeKeyStore : public E2eeKeyStore {
public:
    std::optional<StoredE2eeKey> load(const QString &ownerId) override {
        if (m_key && m_key->ownerId == ownerId)
            return m_key;
        return std::nullopt;
    }
    bool save(const StoredE2eeKey &key) override {
        m_key = key;
        return true;
    }
    void clear() override { m_key.reset(); }

private:
    std::optional<StoredE2eeKey> m_key;
};

// Stores the unlocked DEK in the desktop keyring via `secret-tool`, falling back
// to an owner-only (0600) file when no Secret Service daemon is available.
class KeyringE2eeKeyStore : public E2eeKeyStore {
public:
    explicit KeyringE2eeKeyStore(const QString &fallbackFile, const QString &tool = QStringLiteral("secret-tool"));

    std::optional<StoredE2eeKey> load(const QString &ownerId) override;
    bool save(const StoredE2eeKey &key) override;
    void clear() override;

private:
    bool run(const QStringList &arguments, const QByteArray &input, QByteArray *output) const;

    QString m_file;
    QString m_tool;
};

// OS device-owner verification port for unlocked-device passphrase recovery.
class DeviceOwnerAuth {
public:
    virtual ~DeviceOwnerAuth() = default;
    virtual bool isAvailable() const = 0;
    virtual bool authorize() = 0;
};

// Linux Polkit D-Bus implementation (`com.gsdtaskmanager.gsd.reset-passphrase`, `auth_self`).
// Automatically reports unavailable on `~/.local` dev installs (where polkitd does not load
// user-local policies) or on systems without PolicyKit1.
class PolkitDeviceOwnerAuth : public DeviceOwnerAuth {
public:
    static constexpr const char *actionId = "com.gsdtaskmanager.gsd.reset-passphrase";

    bool isAvailable() const override;
    bool authorize() override;
};
