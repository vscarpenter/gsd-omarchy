#pragma once

#include <QList>
#include <QStringList>
#include <functional>

#include "waketimer.h"

// Wakes the reminders through systemd's user manager. The next reminder is
// a transient timer that runs `gsd remind --due <time>`. Transient units do
// not outlive a logout, so a small unit of our own, enabled for every login,
// runs `gsd remind` to arm the next one again. Nothing runs in between.
class SystemdWakeTimer : public WakeTimer {
    Q_OBJECT

public:
    // The commands and the folder, so a test can point them elsewhere.
    struct Tools {
        QString systemdRun = QStringLiteral("systemd-run");
        QString systemctl = QStringLiteral("systemctl");
        // Where the login unit is kept; empty is ~/.config/systemd/user.
        QString unitDir;
        // Whether there is a login unit at all. It is for the tasks in the
        // usual place: a run on another file arms its timers and no more.
        bool atLogin = true;
    };

    // The program to wake, and what it is told besides: which data file,
    // when that is not the usual one.
    SystemdWakeTimer(const QString &program, const QStringList &extra, const Tools &tools, QObject *parent = nullptr);
    SystemdWakeTimer(const QString &program, const QStringList &extra, QObject *parent = nullptr)
        : SystemdWakeTimer(program, extra, Tools(), parent) {}

    void setEnabled(bool enabled) override;
    void arm(const QDateTime &when) override;
    bool busy() const override { return m_running || !m_jobs.isEmpty(); }

    // The login unit's file, and what it holds.
    QString unitPath() const;
    QString unitText() const;

private:
    struct Job {
        QString tool;
        QStringList arguments;
        // Part of arming: dropped when a newer time comes before it ran.
        bool arming = false;
        // An exit code that is no reason to say anything.
        bool mayFail = false;
        std::function<void()> then;
    };
    void pump();

    QString m_program;
    QStringList m_extra;
    Tools m_tools;
    QList<Job> m_jobs;
    bool m_running = false;
    bool m_enabled = false;
    // The time asked for last; the first asking always goes through, to
    // clear what an earlier run left armed.
    QDateTime m_wanted;
    bool m_asked = false;
};
