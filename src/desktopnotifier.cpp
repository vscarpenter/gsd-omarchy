#include "desktopnotifier.h"

#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QVariantMap>

namespace {
const QString path = QStringLiteral("/org/freedesktop/Notifications");
const QString interface = QStringLiteral("org.freedesktop.Notifications");
} // namespace

DesktopNotifier::DesktopNotifier(const QDBusConnection &connection, const QString &service, QObject *parent)
    : Notifier(parent), m_connection(connection), m_service(service) {
    m_connection.connect(m_service, path, interface, QStringLiteral("ActionInvoked"), this,
                         SLOT(onActionInvoked(uint, QString)));
    m_connection.connect(m_service, path, interface, QStringLiteral("NotificationClosed"), this,
                         SLOT(onNotificationClosed(uint, uint)));
    m_connection.connect(m_service, path, interface, QStringLiteral("ActivationToken"), this,
                         SLOT(onActivationToken(uint, QString)));
}

void DesktopNotifier::show(const QString &taskId, const QString &title, const QString &body,
                           const QList<Action> &actions) {
    // Without a connection the call would never be answered, not even
    // with an error.
    if (!m_connection.isConnected()) {
        emit failed(tr("the desktop's notification service can't be reached"));
        return;
    }
    QStringList buttons;
    for (const Action &action : actions)
        buttons << action.key << action.label;
    // The entry ties the reminder to the app's launcher entry and icon.
    const QVariantMap hints{{QStringLiteral("desktop-entry"), QStringLiteral("gsd")},
                            {QStringLiteral("urgency"), QVariant::fromValue<uchar>(1)}};
    QDBusMessage call = QDBusMessage::createMethodCall(m_service, path, interface, QStringLiteral("Notify"));
    // How long it stays up is the desktop's to decide, hence the -1.
    call << QStringLiteral("GSD") << m_showing.value(taskId, 0u) << QStringLiteral("gsd") << title << body << buttons
         << hints << -1;
    auto *watcher = new QDBusPendingCallWatcher(m_connection.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, taskId](QDBusPendingCallWatcher *finished) { onShown(taskId, finished); });
}

void DesktopNotifier::onShown(const QString &taskId, QDBusPendingCallWatcher *watcher) {
    watcher->deleteLater();
    const QDBusPendingReply<uint> reply = *watcher;
    if (reply.isError()) {
        emit failed(reply.error().message());
        return;
    }
    m_showing.insert(taskId, reply.value());
}

void DesktopNotifier::withdraw(const QString &taskId) {
    const auto showing = m_showing.constFind(taskId);
    if (showing == m_showing.constEnd())
        return;
    QDBusMessage call = QDBusMessage::createMethodCall(m_service, path, interface, QStringLiteral("CloseNotification"));
    call << showing.value();
    m_connection.asyncCall(call);
    m_showing.erase(showing);
}

void DesktopNotifier::onActionInvoked(uint id, const QString &action) {
    // Every app on the desktop hears every reminder's buttons, so only our
    // own numbers count.
    const QString taskId = m_showing.key(id);
    if (!taskId.isEmpty())
        emit chosen(taskId, action);
}

void DesktopNotifier::onNotificationClosed(uint id, uint) {
    const QString taskId = m_showing.key(id);
    if (taskId.isEmpty())
        return;
    m_showing.remove(taskId);
    emit closed(taskId);
}

void DesktopNotifier::onActivationToken(uint id, const QString &token) {
    // The token lets the window come forward when the reminder is pressed.
    // It arrives just before the press, and Qt reads it from here.
    if (!m_showing.key(id).isEmpty())
        qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
}
