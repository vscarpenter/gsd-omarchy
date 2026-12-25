#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>

// What the reminders that run with the app closed know of the app with the
// window: whether it is up, and how to hand it something.
class AppLink : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    // The app with the window is running, and reminds by itself.
    virtual bool running() const = 0;
    // Hands it the button that was pressed on a task's reminder.
    virtual void send(const QString &taskId, const QString &action) = 0;
    // Starts it, with the task selected.
    virtual void open(const QString &taskId) = 0;
};

// The link over the session bus, where the app with the window answers to
// a name of its own.
class DBusAppLink : public AppLink {
    Q_OBJECT

public:
    // The program to start, and what it is told besides, as for a WakeTimer.
    DBusAppLink(const QString &program, const QStringList &extra, QObject *parent = nullptr);

    bool running() const override;
    void send(const QString &taskId, const QString &action) override;
    void open(const QString &taskId) override;

private:
    QString m_program;
    QStringList m_extra;
};

// The other end: the app with the window, listening under its name.
class AppService : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.gsdtaskmanager.gsd")

public:
    using QObject::QObject;
    // Takes the name. False when it is taken: another window is up.
    bool listen();

public slots:
    // A reminder's button, pressed while the app was thought closed. The
    // token lets the window come forward for it.
    void Reminder(const QString &taskId, const QString &action, const QString &token);
    // An address the desktop opened with GSD, such as the one a sign-in
    // in the browser returns to.
    void OpenUrl(const QString &url, const QString &token);

signals:
    void reminderChosen(const QString &taskId, const QString &action);
    void urlOpened(const QUrl &url);
};

// Hands an address to the app with the window. False when none is up.
bool handUrlToRunningApp(const QString &url);
