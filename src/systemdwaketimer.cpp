#include "systemdwaketimer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>

namespace {

const QString loginUnit = QStringLiteral("gsd-reminders.service");

// One word of a unit's command line: quoted, with what systemd would read
// as its own escaped.
QString word(const QString &text) {
    QString quoted = text;
    quoted.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    quoted.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    quoted.replace(QLatin1Char('%'), QStringLiteral("%%"));
    quoted.replace(QLatin1Char('$'), QStringLiteral("$$"));
    return QLatin1Char('"') + quoted + QLatin1Char('"');
}

} // namespace

SystemdWakeTimer::SystemdWakeTimer(const QString &program, const QStringList &extra, const Tools &tools, QObject *parent)
    : WakeTimer(parent), m_program(program), m_extra(extra), m_tools(tools) {
    if (m_tools.unitDir.isEmpty())
        m_tools.unitDir = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + QStringLiteral("/systemd/user");
}

QString SystemdWakeTimer::unitPath() const {
    return m_tools.unitDir + QLatin1Char('/') + loginUnit;
}

QString SystemdWakeTimer::unitText() const {
    QStringList command{word(m_program), QStringLiteral("remind")};
    for (const QString &argument : m_extra)
        command << word(argument);
    return QStringLiteral("# Written by GSD, and removed by it when reminders are turned off.\n"
                          "[Unit]\n"
                          "Description=GSD reminders: plan the next one after login\n"
                          "\n"
                          "[Service]\n"
                          "Type=oneshot\n"
                          "ExecStart=%1\n"
                          "\n"
                          "[Install]\n"
                          "WantedBy=default.target\n")
        .arg(command.join(QLatin1Char(' ')));
}

void SystemdWakeTimer::setEnabled(bool enabled) {
    m_enabled = enabled;
    const QString path = unitPath();
    if (enabled && !m_tools.atLogin) {
        // Timers only, which arm() makes.
    } else if (enabled) {
        // Written again only when it says something else: a new place for
        // the program, say.
        QFile existing(path);
        const QByteArray wanted = unitText().toUtf8();
        if (existing.open(QIODevice::ReadOnly) && existing.readAll() == wanted)
            return;
        existing.close();
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        if (!QDir().mkpath(m_tools.unitDir) || !file.open(QIODevice::WriteOnly) || file.write(wanted) != wanted.size()
            || !file.commit()) {
            emit failed(file.errorString());
            return;
        }
        m_jobs << Job{m_tools.systemctl, {QStringLiteral("--user"), QStringLiteral("enable"), loginUnit}, false, false, {}};
    } else {
        // Whatever was armed goes too, whether or not this run armed it.
        m_asked = false;
        arm({});
        if (QFileInfo::exists(path))
            m_jobs << Job{m_tools.systemctl,
                          {QStringLiteral("--user"), QStringLiteral("disable"), loginUnit},
                          false,
                          true,
                          [path] { QFile::remove(path); }};
    }
    pump();
}

void SystemdWakeTimer::arm(const QDateTime &when) {
    if (m_asked && when == m_wanted)
        return;
    m_asked = true;
    m_wanted = when;
    // A time that was waiting its turn is overtaken by this one.
    m_jobs.removeIf([](const Job &job) { return job.arming; });
    m_jobs << Job{m_tools.systemctl,
                  {QStringLiteral("--user"), QStringLiteral("stop"), QStringLiteral("gsd-reminder-*.timer")},
                  true,
                  true,
                  {}};
    if (when.isValid() && m_enabled) {
        // Each timer has a name of its own: the one before may still be
        // running, with its reminder on screen.
        const QString unit = QStringLiteral("gsd-reminder-%1").arg(QDateTime::currentMSecsSinceEpoch());
        QStringList arguments{QStringLiteral("--user"),
                              QStringLiteral("--quiet"),
                              QStringLiteral("--collect"),
                              QStringLiteral("--unit=") + unit,
                              QStringLiteral("--description=GSD reminder"),
                              QStringLiteral("--on-calendar=")
                                  + when.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) + QStringLiteral(" UTC"),
                              // A timer is a minute loose unless told otherwise.
                              QStringLiteral("--timer-property=AccuracySec=1s"),
                              m_program,
                              QStringLiteral("remind"),
                              QStringLiteral("--due"),
                              QString::number(when.toMSecsSinceEpoch())};
        arguments << m_extra;
        m_jobs << Job{m_tools.systemdRun, arguments, true, false, {}};
    }
    pump();
}

void SystemdWakeTimer::pump() {
    if (m_running)
        return;
    if (m_jobs.isEmpty()) {
        emit idle();
        return;
    }
    const Job job = m_jobs.takeFirst();
    m_running = true;
    auto *process = new QProcess(this);
    auto finish = [this, process, job](bool ok) {
        const QString said = QString::fromUtf8(process->readAllStandardError()).trimmed();
        process->deleteLater();
        if (!ok && !job.mayFail)
            emit failed(said.isEmpty() ? process->errorString() : said);
        if (job.then)
            job.then();
        m_running = false;
        pump();
    };
    connect(process, &QProcess::finished, this,
            [finish](int code, QProcess::ExitStatus status) { finish(status == QProcess::NormalExit && code == 0); });
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        // The others are followed by finished(), which then reports.
        if (error == QProcess::FailedToStart)
            finish(false);
    });
    process->start(job.tool, job.arguments);
}
