#include "applink.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QProcess>

namespace {
const QString service = QStringLiteral("com.gsdtaskmanager.gsd");
const QString path = QStringLiteral("/com/gsdtaskmanager/gsd");
} // namespace

DBusAppLink::DBusAppLink(const QString &program, const QStringList &extra, QObject *parent)
    : AppLink(parent), m_program(program), m_extra(extra) {}

bool DBusAppLink::running() const {
    const auto *bus = QDBusConnection::sessionBus().interface();
    return bus && bus->isServiceRegistered(service).value();
}

void DBusAppLink::send(const QString &taskId, const QString &action) {
    QDBusMessage call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("Reminder"));
    call << taskId << action << qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
    // Waited for, briefly: this process may be about to end.
    QDBusConnection::sessionBus().call(call, QDBus::Block, 2000);
}

void DBusAppLink::open(const QString &taskId) {
    // Started as a unit of its own: a program started from here would be
    // stopped with this one, which ends once its reminders are dealt with.
    QStringList arguments{QStringLiteral("--user"), QStringLiteral("--quiet"), QStringLiteral("--collect"),
                          QStringLiteral("--description=GSD")};
    if (const QString token = qEnvironmentVariable("XDG_ACTIVATION_TOKEN"); !token.isEmpty())
        arguments << QStringLiteral("--setenv=XDG_ACTIVATION_TOKEN=") + token;
    arguments << m_program << m_extra << QStringLiteral("--select") << taskId;
    QProcess::startDetached(QStringLiteral("systemd-run"), arguments);
}

bool AppService::listen() {
    QDBusConnection bus = QDBusConnection::sessionBus();
    return bus.registerObject(path, this, QDBusConnection::ExportAllSlots) && bus.registerService(service);
}

void AppService::Reminder(const QString &taskId, const QString &action, const QString &token) {
    if (!token.isEmpty())
        qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    emit reminderChosen(taskId, action);
}

void AppService::OpenUrl(const QString &url, const QString &token) {
    if (!token.isEmpty())
        qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    emit urlOpened(QUrl(url));
}

bool handUrlToRunningApp(const QString &url) {
    const auto *bus = QDBusConnection::sessionBus().interface();
    if (!bus || !bus->isServiceRegistered(service).value())
        return false;
    QDBusMessage call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("OpenUrl"));
    call << url << qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
    QDBusConnection::sessionBus().call(call, QDBus::Block, 2000);
    return true;
}
