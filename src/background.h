#pragma once

#include <QDateTime>
#include <QObject>
#include <QSet>
#include <optional>

#include "applink.h"
#include "notifier.h"
#include "reminders.h"
#include "taskstore.h"
#include "waketimer.h"

// The reminders with the app closed: one run of `gsd remind`. It shows what
// has come due, arms the timer for the next one, and stays only as long as
// a reminder of its own is on screen, to answer its buttons. When the app
// with the window is up, that one reminds, and this one steps aside.
class BackgroundReminders : public QObject {
    Q_OBJECT

public:
    BackgroundReminders(TaskStore *store, Notifier *notifier, WakeTimer *wake, AppLink *app, QObject *parent = nullptr);

    // With a time, the timer armed for it has gone off: what was due by
    // then is shown. Without, it is a login, and only the next is armed.
    void run(const std::optional<QDateTime> &due);

signals:
    // Nothing left to wait for: the process can end.
    void finished();

private:
    void onChosen(const QString &taskId, const QString &action);
    void settle(const QString &taskId);
    void maybeFinish();

    TaskStore *m_store;
    Notifier *m_notifier;
    WakeTimer *m_wake;
    AppLink *m_app;
    ReminderScheduler *m_scheduler = nullptr;
    // The reminders of this run still on screen.
    QSet<QString> m_showing;
    // Set once a run has shown and armed what it was going to.
    bool m_ran = false;
};
