#include "tokenstore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>

namespace {

// What the keyring files the token under.
const QStringList attributes{QStringLiteral("application"), QStringLiteral("com.gsdtaskmanager.gsd"),
                             QStringLiteral("purpose"), QStringLiteral("sync")};

} // namespace

KeyringTokenStore::KeyringTokenStore(const QString &fallbackFile, const QString &tool) : m_file(fallbackFile), m_tool(tool) {}

bool KeyringTokenStore::run(const QStringList &arguments, const QByteArray &input, QByteArray *output) const {
    QProcess process;
    process.start(m_tool, arguments);
    if (!process.waitForStarted(5000))
        return false;
    process.write(input);
    process.closeWriteChannel();
    // A locked keyring asks for its password first, and that takes a person.
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished(1000);
        return false;
    }
    if (output)
        *output = process.readAllStandardOutput();
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QString KeyringTokenStore::load() {
    QByteArray found;
    if (run(QStringList{QStringLiteral("lookup")} + attributes, {}, &found) && !found.trimmed().isEmpty())
        return QString::fromUtf8(found.trimmed());
    QFile file(m_file);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll().trimmed()) : QString();
}

bool KeyringTokenStore::save(const QString &token) {
    if (run(QStringList{QStringLiteral("store"), QStringLiteral("--label=GSD sync")} + attributes, token.toUtf8(), nullptr)) {
        QFile::remove(m_file);
        return true;
    }
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    QSaveFile file(m_file);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    // Before the token is in it: the file is the owner's alone from the start.
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(token.toUtf8());
    return file.commit();
}

void KeyringTokenStore::clear() {
    run(QStringList{QStringLiteral("clear")} + attributes, {}, nullptr);
    QFile::remove(m_file);
}
