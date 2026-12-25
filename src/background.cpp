#include "background.h"

#include <QTimer>

BackgroundReminders::BackgroundReminders(TaskStore *store, Notifier *notifier, WakeTimer *wake, AppLink *app, QObject *parent)
    : QObject(parent), m_store(store), m_notifier(notifier), m_wake(wake), m_app(app) {
    connect(m_notifier, &Notifier::chosen, this, &BackgroundReminders::onChosen);
    connect(m_notifier, &Notifier::closed, this, &BackgroundReminders::settle);
    // A reminder that could not be shown is not one to wait on.
    connect(m_notifier, &Notifier::failed, this, [this](const QString &reason) {
        qWarning("gsd: a reminder could not be shown: %s", qPrintable(reason));
        m_showing.clear();
        maybeFinish();
    });
    connect(m_wake, &WakeTimer::idle, this, &BackgroundReminders::maybeFinish);
    connect(m_wake, &WakeTimer::failed, this,
            [](const QString &reason) { qWarning("gsd: the next reminder could not be armed: %s", qPrintable(reason)); });
}

void BackgroundReminders::run(const std::optional<QDateTime> &due) {
    const bool wanted = m_store->reminderSettings().enabled
                        && m_store->setting(QStringLiteral("remindWhenClosed"), QStringLiteral("1")) != QLatin1String("0");
    // The app with the window reminds by itself, and arms the timer too.
    if (!wanted || m_app->running()) {
        QTimer::singleShot(0, this, &BackgroundReminders::finished);
        return;
    }
    m_wake->setEnabled(true);
    m_scheduler = new ReminderScheduler(m_store, m_notifier, this, ReminderScheduler::OnDemand);
    connect(m_scheduler, &ReminderScheduler::reminded, this, [this](const QString &taskId) { m_showing << taskId; });
    m_scheduler->setWakeTimer(m_wake);
    if (due)
        m_scheduler->showDue(*due);
    else
        m_scheduler->check();
    // A reminder left on screen for a day is not going to be answered here.
    QTimer::singleShot(24 * 60 * 60 * 1000, this, &BackgroundReminders::finished);
    // Only now is there an end to look for: until the next reminder was
    // armed, a wake timer with nothing to do yet did not mean done.
    m_ran = true;
    QTimer::singleShot(0, this, &BackgroundReminders::maybeFinish);
}

void BackgroundReminders::onChosen(const QString &taskId, const QString &action) {
    if (m_app->running()) {
        // The window opened meanwhile, and what it holds is the truth now.
        m_app->send(taskId, action);
    } else {
        // The app may have come and gone since this run read the tasks.
        m_store->reload();
        const auto task = m_store->task(taskId);
        if (!task) {
            // Deleted meanwhile: nothing to do with it.
        } else if (action == QLatin1String("complete")) {
            if (!task->completed)
                m_store->setCompleted(taskId, true);
        } else if (action == QLatin1String("snooze")) {
            m_store->snooze(taskId, m_store->currentTime().addSecs(3600));
        } else {
            m_app->open(taskId);
        }
    }
    settle(taskId);
}

void BackgroundReminders::settle(const QString &taskId) {
    m_showing.remove(taskId);
    maybeFinish();
}

void BackgroundReminders::maybeFinish() {
    if (m_ran && m_showing.isEmpty() && !m_wake->busy())
        emit finished();
}
