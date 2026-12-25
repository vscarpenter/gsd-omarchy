#pragma once

#include <QList>
#include <QObject>
#include <QString>

// Shows a reminder outside the window, and says what was done with it. The
// desktop's notification service is one of these; tests bring their own.
class Notifier : public QObject {
    Q_OBJECT

public:
    struct Action {
        // What comes back in chosen(), and what the button says.
        QString key;
        QString label;
    };

    using QObject::QObject;

    // Shows a task's reminder, in place of one already showing for it.
    virtual void show(const QString &taskId, const QString &title, const QString &body,
                      const QList<Action> &actions) = 0;
    // Takes a task's reminder away, if one is showing.
    virtual void withdraw(const QString &taskId) = 0;

signals:
    // A button on the reminder was pressed, or the reminder itself, which
    // is the action "default".
    void chosen(const QString &taskId, const QString &action);
    // A task's reminder left the screen: dismissed, or timed out.
    void closed(const QString &taskId);
    // The reminder could not be shown, and why.
    void failed(const QString &reason);
};
