#pragma once

#include <QDBusConnection>
#include <QHash>

#include "notifier.h"

class QDBusPendingCallWatcher;

// Reminders through the desktop's notification service, which on Omarchy is
// the shell: org.freedesktop.Notifications on the session bus.
class DesktopNotifier : public Notifier {
    Q_OBJECT

public:
    // The connection and the service's name are given so that a test can
    // stand in for the desktop; a peer connection has no service names.
    explicit DesktopNotifier(const QDBusConnection &connection = QDBusConnection::sessionBus(),
                             const QString &service = QStringLiteral("org.freedesktop.Notifications"),
                             QObject *parent = nullptr);

    void show(const QString &taskId, const QString &title, const QString &body, const QList<Action> &actions) override;
    void withdraw(const QString &taskId) override;

private slots:
    void onActionInvoked(uint id, const QString &action);
    void onNotificationClosed(uint id, uint reason);
    void onActivationToken(uint id, const QString &token);

private:
    void onShown(const QString &taskId, QDBusPendingCallWatcher *watcher);

    QDBusConnection m_connection;
    QString m_service;
    // The service's number for each task's reminder that is still showing.
    QHash<QString, uint> m_showing;
};
