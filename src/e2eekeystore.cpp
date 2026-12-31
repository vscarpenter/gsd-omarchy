#include "e2eekeystore.h"

#include "e2eecrypto.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QVariantMap>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {

const QStringList kKeyringAttributes{QStringLiteral("application"), QStringLiteral("com.gsdtaskmanager.gsd"),
                                     QStringLiteral("purpose"), QStringLiteral("e2ee-dek")};

#ifdef Q_OS_LINUX
quint64 processStartTimeTicks() {
    QFile statFile(QStringLiteral("/proc/self/stat"));
    if (!statFile.open(QIODevice::ReadOnly))
        return 0;
    const QByteArray raw = statFile.readAll();
    const qsizetype rparen = raw.lastIndexOf(')');
    if (rparen < 0)
        return 0;
    const QList<QByteArray> fields = raw.mid(rparen + 2).split(' ');
    // Field 22 in /proc/pid/stat is starttime; index 19 after the closing ')' of comm.
    if (fields.size() <= 19)
        return 0;
    return fields[19].toULongLong();
}
#endif

} // namespace

QByteArray StoredE2eeKey::dekBytes() const {
    return E2eeCrypto::decodeBase64Url(dekBase64Url);
}

QJsonObject StoredE2eeKey::toJson() const {
    return {{QStringLiteral("ownerId"), ownerId},
            {QStringLiteral("vaultUuid"), vaultUuid},
            {QStringLiteral("keyVersion"), keyVersion},
            {QStringLiteral("dekBase64Url"), dekBase64Url}};
}

std::optional<StoredE2eeKey> StoredE2eeKey::fromJson(const QJsonObject &obj) {
    const QString owner = obj.value(QStringLiteral("ownerId")).toString();
    const QString uuid = obj.value(QStringLiteral("vaultUuid")).toString();
    const int kv = obj.value(QStringLiteral("keyVersion")).toInt(0);
    const QString dek = obj.value(QStringLiteral("dekBase64Url")).toString();
    if (owner.isEmpty() || uuid.isEmpty() || kv < 1 || dek.isEmpty())
        return std::nullopt;
    return StoredE2eeKey{owner, uuid, kv, dek};
}

QJsonObject E2eePin::toJson() const {
    return {{QStringLiteral("ownerId"), ownerId},
            {QStringLiteral("vaultUuid"), vaultUuid},
            {QStringLiteral("vaultVersion"), vaultVersion},
            {QStringLiteral("keyVersion"), keyVersion}};
}

std::optional<E2eePin> E2eePin::fromJson(const QJsonObject &obj) {
    const QString owner = obj.value(QStringLiteral("ownerId")).toString();
    const QString uuid = obj.value(QStringLiteral("vaultUuid")).toString();
    const int vv = obj.value(QStringLiteral("vaultVersion")).toInt(0);
    const int kv = obj.value(QStringLiteral("keyVersion")).toInt(0);
    if (owner.isEmpty() || uuid.isEmpty() || vv < 1 || kv < 1)
        return std::nullopt;
    return E2eePin{owner, uuid, vv, kv};
}

KeyringE2eeKeyStore::KeyringE2eeKeyStore(const QString &fallbackFile, const QString &tool)
    : m_file(fallbackFile), m_tool(tool) {}

bool KeyringE2eeKeyStore::run(const QStringList &arguments, const QByteArray &input, QByteArray *output) const {
    QProcess process;
    process.start(m_tool, arguments);
    if (!process.waitForStarted(5000))
        return false;
    process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished(1000);
        return false;
    }
    if (output)
        *output = process.readAllStandardOutput();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

std::optional<StoredE2eeKey> KeyringE2eeKeyStore::load(const QString &ownerId) {
    QByteArray raw;
    if (!run(QStringList{QStringLiteral("lookup")} + kKeyringAttributes, {}, &raw) || raw.trimmed().isEmpty()) {
        QFile file(m_file);
        if (file.open(QIODevice::ReadOnly))
            raw = file.readAll().trimmed();
    }
    if (raw.isEmpty())
        return std::nullopt;
    const auto parsed = StoredE2eeKey::fromJson(QJsonDocument::fromJson(raw).object());
    if (!parsed || parsed->ownerId != ownerId)
        return std::nullopt;
    return parsed;
}

bool KeyringE2eeKeyStore::save(const StoredE2eeKey &key) {
    const QByteArray bytes = QJsonDocument(key.toJson()).toJson(QJsonDocument::Compact);
    if (run(QStringList{QStringLiteral("store"), QStringLiteral("--label=GSD sync encryption key")} + kKeyringAttributes,
            bytes, nullptr)) {
        QFile::remove(m_file);
        return true;
    }
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    QSaveFile file(m_file);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(bytes);
    return file.commit();
}

void KeyringE2eeKeyStore::clear() {
    run(QStringList{QStringLiteral("clear")} + kKeyringAttributes, {}, nullptr);
    QFile::remove(m_file);
}

bool PolkitDeviceOwnerAuth::isAvailable() const {
#ifdef Q_OS_LINUX
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected())
        return false;
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.PolicyKit1"),
        QStringLiteral("/org/freedesktop/PolicyKit1/Authority"),
        QStringLiteral("org.freedesktop.PolicyKit1.Authority"),
        QStringLiteral("EnumerateActions"));
    msg << QString();
    const QDBusMessage reply = bus.call(msg, QDBus::Block, 3000);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return false;
    const QDBusArgument listArg = reply.arguments().constFirst().value<QDBusArgument>();
    if (listArg.currentType() != QDBusArgument::ArrayType)
        return false;
    bool found = false;
    listArg.beginArray();
    while (!listArg.atEnd()) {
        QString id;
        listArg.beginStructure();
        listArg >> id;
        // Skip remaining 9 fields of ActionDescription struct (ssssssuuuua{ss}).
        while (!listArg.atEnd()) {
            QVariant sink;
            listArg >> sink;
        }
        listArg.endStructure();
        if (id == QLatin1String(actionId)) {
            found = true;
            break;
        }
    }
    listArg.endArray();
    return found;
#else
    return false;
#endif
}

bool PolkitDeviceOwnerAuth::authorize() {
#ifdef Q_OS_LINUX
    if (!isAvailable())
        return false;
    QDBusConnection bus = QDBusConnection::systemBus();
    if (!bus.isConnected())
        return false;
    const quint32 pid = static_cast<quint32>(QCoreApplication::applicationPid());
    const quint64 startTime = processStartTimeTicks();
    const quint32 uid = static_cast<quint32>(::geteuid());

    QDBusArgument subject;
    subject.beginStructure();
    subject << QStringLiteral("unix-process");
    subject.beginMap(QMetaType::QString, qMetaTypeId<QDBusVariant>());
    subject.beginMapEntry();
    subject << QStringLiteral("pid") << QDBusVariant(pid);
    subject.endMapEntry();
    subject.beginMapEntry();
    subject << QStringLiteral("start-time") << QDBusVariant(startTime);
    subject.endMapEntry();
    subject.beginMapEntry();
    subject << QStringLiteral("uid") << QDBusVariant(uid);
    subject.endMapEntry();
    subject.endMap();
    subject.endStructure();

    QDBusArgument details;
    details.beginMap(QMetaType::QString, QMetaType::QString);
    details.endMap();

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.PolicyKit1"),
        QStringLiteral("/org/freedesktop/PolicyKit1/Authority"),
        QStringLiteral("org.freedesktop.PolicyKit1.Authority"),
        QStringLiteral("CheckAuthorization"));
    // flags = 1 (AllowUserInteraction), cancellation_id = ""
    msg << QVariant::fromValue(subject) << QString::fromLatin1(actionId) << QVariant::fromValue(details)
        << static_cast<quint32>(1) << QString();

    const QDBusMessage reply = bus.call(msg, QDBus::Block, 120000);
    if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty())
        return false;
    const QDBusArgument resultArg = reply.arguments().constFirst().value<QDBusArgument>();
    bool isAuthorized = false;
    bool isChallenge = false;
    resultArg.beginStructure();
    resultArg >> isAuthorized >> isChallenge;
    resultArg.endStructure();
    return isAuthorized;
#else
    return false;
#endif
}
