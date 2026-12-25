#pragma once

#include <QDateTime>
#include <QObject>
#include <QString>

// Gets the reminders looked at when the app is closed: at the time of the
// next one, and once after each login. systemd's user timers are one of
// these; tests bring their own.
class WakeTimer : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    // Reminding while closed is wanted, or no longer is. On, it sets up
    // what plans the reminders again after a login. Off, it takes that
    // away, and whatever was armed with it.
    virtual void setEnabled(bool enabled) = 0;
    // The next reminder is due then, in place of whatever time was armed.
    // An invalid time is none ahead.
    virtual void arm(const QDateTime &when) = 0;
    // Still carrying out what it was asked: wait for idle() before quitting.
    virtual bool busy() const = 0;

signals:
    void idle();
    // It could not be set up, and why.
    void failed(const QString &reason);
};
