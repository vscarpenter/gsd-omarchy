#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>

#include "notifier.h"
#include "taskstore.h"
#include "waketimer.h"

// Shows each task's reminder when its time comes. It sleeps until the next
// one is due and is woken by anything that could move it: a change to the
// tasks, the machine waking up, the window coming forward. Reminders are
// only shown while the app runs; one whose time passed while it was closed
// is not shown late.
class ReminderScheduler : public QObject {
    Q_OBJECT

public:
    // Timed, it wakes by itself when a reminder comes due, as the app with
    // the window does. On demand, it shows only what it is asked to, and
    // leaves the waking to its wake timer.
    enum Mode { Timed, OnDemand };

    ReminderScheduler(TaskStore *store, Notifier *notifier, QObject *parent = nullptr, Mode mode = Timed);

    // What is told of the next reminder's time, so that it comes with the
    // app closed too. None by default.
    void setWakeTimer(WakeTimer *wake);
    // Shows what was due by then, for a timer that was armed for that time
    // and may have gone off late, after the machine slept.
    void showDue(const QDateTime &plannedAt);

    // When the next reminder is due, or invalid with none ahead.
    QDateTime next() const;

public slots:
    // Shows what has come due and plans what is ahead.
    void check();
    // The machine is going to sleep (true) or has woken (false). The timer
    // does not count time asleep, so a wake is a reason to look.
    void sleeping(bool goingToSleep);

signals:
    // A reminder was shown for this task.
    void reminded(const QString &taskId);
    // Time has moved on in a way the window shows: a snooze ran out.
    void moved();

private:
    QString bodyFor(const Task &task) const;
    void show(const Task &task);
    void plan(const QDateTime &now);

    TaskStore *m_store;
    Notifier *m_notifier;
    WakeTimer *m_wake = nullptr;
    Mode m_mode;
    QTimer m_timer;
    // What the last look planned: each task's reminder time.
    QHash<QString, QDateTime> m_planned;
    // The tasks with a reminder on screen, to take it away when they go.
    QSet<QString> m_showing;
    // When the next snooze runs out, so the window can stop saying so.
    QDateTime m_snoozeEnds;
    bool m_checking = false;
    bool m_again = false;
};
