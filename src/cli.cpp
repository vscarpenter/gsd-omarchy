#include "cli.h"

#include "analytics.h"
#include "backup.h"
#include "captureparser.h"
#include "dependencies.h"
#include "duedate.h"
#include "escalation.h"
#include "smartview.h"
#include "taskstore.h"
#include "timetracking.h"
#include "topthree.h"
#include "weeklysweep.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <cstdio>

namespace Cli {

namespace {

const QSet<QString> &headlessCommands() {
    static const QSet<QString> cmds{
        QStringLiteral("add"),        QStringLiteral("list"),     QStringLiteral("show"),
        QStringLiteral("complete"),   QStringLiteral("done"),     QStringLiteral("uncomplete"),
        QStringLiteral("subtask"),    QStringLiteral("move"),     QStringLiteral("save"),
        QStringLiteral("delete"),     QStringLiteral("timer"),    QStringLiteral("today"),
        QStringLiteral("status"),     QStringLiteral("stats"),    QStringLiteral("export"),
        QStringLiteral("e2ee"),       QStringLiteral("skill"),    QStringLiteral("help"),
    };
    return cmds;
}

QString firstPositional(int argc, char *argv[]) {
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--"))
            return i + 1 < argc ? QString::fromLocal8Bit(argv[i + 1]) : QString();
        if (arg == QLatin1String("--data") || arg == QLatin1String("--select") || arg == QLatin1String("--due")) {
            ++i;
            continue;
        }
        if (arg.startsWith(QLatin1Char('-')))
            continue;
        return arg;
    }
    return {};
}

QString quadrantIdName(Quadrant q) {
    switch (q) {
    case Quadrant::DoFirst:
        return QStringLiteral("do-first");
    case Quadrant::Schedule:
        return QStringLiteral("schedule");
    case Quadrant::Delegate:
        return QStringLiteral("delegate");
    case Quadrant::Eliminate:
        return QStringLiteral("eliminate");
    }
    return QStringLiteral("eliminate");
}

QString quadrantTitle(Quadrant q) {
    switch (q) {
    case Quadrant::DoFirst:
        return QStringLiteral("Do First");
    case Quadrant::Schedule:
        return QStringLiteral("Schedule");
    case Quadrant::Delegate:
        return QStringLiteral("Delegate");
    case Quadrant::Eliminate:
        return QStringLiteral("Eliminate");
    }
    return QStringLiteral("Eliminate");
}

std::optional<Quadrant> parseQuadrantSpec(const QString &spec) {
    const QString s = spec.trimmed().toLower();
    if (s == QLatin1String("1") || s == QLatin1String("q1") || s == QLatin1String("do-first")
        || s == QLatin1String("dofirst") || s == QLatin1String("urgent-important"))
        return Quadrant::DoFirst;
    if (s == QLatin1String("2") || s == QLatin1String("q2") || s == QLatin1String("schedule")
        || s == QLatin1String("not-urgent-important"))
        return Quadrant::Schedule;
    if (s == QLatin1String("3") || s == QLatin1String("q3") || s == QLatin1String("delegate")
        || s == QLatin1String("urgent-not-important"))
        return Quadrant::Delegate;
    if (s == QLatin1String("4") || s == QLatin1String("q4") || s == QLatin1String("eliminate")
        || s == QLatin1String("not-urgent-not-important"))
        return Quadrant::Eliminate;
    return std::nullopt;
}

bool matrixOrder(const Task &a, const Task &b) {
    if (a.completed != b.completed)
        return !a.completed;
    if (a.completed) {
        if (a.completedAt != b.completedAt)
            return a.completedAt.isValid() && (!b.completedAt.isValid() || a.completedAt > b.completedAt);
    } else if (a.dueDate != b.dueDate) {
        return a.dueDate.isValid() && (!b.dueDate.isValid() || a.dueDate < b.dueDate);
    }
    if (a.createdAt != b.createdAt)
        return a.createdAt > b.createdAt;
    return a.id < b.id;
}

QJsonObject taskToCliJson(const Task &task, const TaskStore &store, const QHash<QString, int> &todayRanks = {}) {
    const QTimeZone zone = store.timeZone();
    const QDate today = store.today();
    const QDateTime now = store.currentTime();
    QJsonObject obj = task.toJson();
    obj[QStringLiteral("quadrantIndex")] = static_cast<int>(task.quadrant()) + 1;
    obj[QStringLiteral("quadrantKey")] = quadrantIdName(task.quadrant());
    obj[QStringLiteral("quadrantName")] = quadrantTitle(task.quadrant());
    obj[QStringLiteral("saved")] = task.savedAt.isValid();
    obj[QStringLiteral("trackedMinutes")] = TimeTracking::spent(task);
    if (const auto since = TimeTracking::runningSince(task)) {
        obj[QStringLiteral("timerRunning")] = true;
        obj[QStringLiteral("timerStartedAtMs")] = static_cast<double>(since->toMSecsSinceEpoch());
    } else {
        obj[QStringLiteral("timerRunning")] = false;
    }
    if (task.dueDate.isValid()) {
        const QDate dueDay = DueTime::dateOf(task.dueDate, zone);
        obj[QStringLiteral("dueLocalDate")] = dueDay.toString(Qt::ISODate);
        if (const auto t = DueTime::timeOf(task.dueDate, zone))
            obj[QStringLiteral("dueLocalTime")] = t->toString(QStringLiteral("HH:mm"));
        obj[QStringLiteral("overdue")] = !task.completed && !task.savedAt.isValid() && dueDay < today;
        obj[QStringLiteral("dueToday")] = !task.completed && !task.savedAt.isValid() && dueDay == today;
    } else {
        obj[QStringLiteral("overdue")] = false;
        obj[QStringLiteral("dueToday")] = false;
    }
    const Escalation::Result esc =
        Escalation::evaluate(task, now, Escalation::windowDaysForSetting(store.escalationWindow()), zone);
    obj[QStringLiteral("escalating")] = esc.escalating;
    obj[QStringLiteral("todayRank")] = todayRanks.value(task.id, 0);
    return obj;
}

QString resolveTaskId(const TaskStore &store, const QString &query, QString *errorOut) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("Missing task id");
        return {};
    }
    if (store.task(trimmed).has_value())
        return trimmed;
    QStringList matches;
    for (const Task &task : store.tasks()) {
        if (task.id.startsWith(trimmed))
            matches << task.id;
    }
    if (matches.size() == 1)
        return matches.first();
    if (matches.size() > 1) {
        if (errorOut)
            *errorOut = QStringLiteral("Ambiguous task id prefix '%1' (%2 matches)").arg(trimmed).arg(matches.size());
        return {};
    }
    if (errorOut)
        *errorOut = QStringLiteral("No task found with id '%1'").arg(trimmed);
    return {};
}

void writeJson(QTextStream &out, const QJsonObject &obj) {
    out << QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)) << '\n';
}

void writeJson(QTextStream &out, const QJsonArray &arr) {
    out << QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)) << '\n';
}

int fail(QTextStream &err, const QString &message) {
    err << "gsd: " << message << '\n';
    return 1;
}

QString helpText() {
    return QStringLiteral(
        "Usage: gsd [options] [command]\n"
        "An Eisenhower matrix for your tasks, kept on this machine.\n\n"
        "Window:\n"
        "  open [backup.json]              Open the GSD window (default with no command)\n\n"
        "Headless commands (need no display; pass --json for structured output):\n"
        "  status                          Summary of active/overdue counts, running timer, and Today picks\n"
        "  list [filters]                  List tasks (--quadrant 1..4, --tag, --search, --view, --saved, --archived, --trashed, --all)\n"
        "  show <id>                       Show full details of a task\n"
        "  add <text...> [options]         Add a task with shorthand (!!, !, *, #tag, URLs) and --due/--time/--note/--today\n"
        "  complete <id> [--undo]          Mark a task completed (alias: done), or incomplete with --undo\n"
        "  subtask <id> <index|--add txt>  Toggle a 1-based/id subtask or add one\n"
        "  move <id> <1..4|saved>          Move a task to a quadrant or Saved (alias: save <id>)\n"
        "  timer [start|stop|toggle] [id]  Start, stop, or toggle a task's timer (or stop all running timers)\n"
        "  today [add <id>|remove <id>|clear]  View or update Today's top three picks\n"
        "  delete <id>                     Move a task to Trash\n"
        "  stats [--days 7|30|90]          Review metrics, streaks, quadrant breakdown, and upcoming deadlines\n"
        "  export [output.json]            Write a cross-platform JSON backup (stdout if omitted)\n"
        "  e2ee [status]                   Inspect local end-to-end encryption vault pin status\n"
        "  skill [install]                 Print the coding-agent skill, or install it to ~/.agents/skills/gsd\n\n"
        "Global options:\n"
        "  --data <file>                   Use <file> instead of ~/.local/share/gsd/gsd.sqlite\n"
        "  --json                          Print machine-readable JSON on stdout\n"
        "  -h, --help                      Show help\n"
        "  -v, --version                   Show version\n");
}

} // namespace

bool isHeadlessCommand(int argc, char *argv[]) {
    return headlessCommands().contains(firstPositional(argc, argv));
}

QString skillMarkdown() {
    return QStringLiteral(
        "---\n"
        "name: gsd\n"
        "description: >\n"
        "  Manage tasks in the user's local GSD Eisenhower Matrix on Linux (`~/.local/share/gsd/gsd.sqlite`)\n"
        "  using headless `gsd` CLI commands (`--json`). Use whenever asked to inspect, add, complete, schedule,\n"
        "  time, prioritize Today's top three, or review GSD tasks from the terminal without opening a GUI.\n"
        "---\n\n"
        "# GSD Task Manager CLI\n\n"
        "`gsd` manages an Eisenhower Matrix stored in `~/.local/share/gsd/gsd.sqlite` (override with `--data <file>`).\n"
        "Every headless subcommand runs without a display, accepts `--json`, exits `0` on success or `1` on failure,\n"
        "and writes errors to `stderr`.\n\n"
        "## Quadrants & Shorthand\n\n"
        "- `1` / `do-first`: Urgent & important (`!!` in capture text)\n"
        "- `2` / `schedule`: Important, not urgent (`*` in capture text)\n"
        "- `3` / `delegate`: Urgent, not important (`!` in capture text)\n"
        "- `4` / `eliminate`: Neither (default when no marker is given)\n"
        "- `#tag` adds tags; URLs in capture text move automatically into the task note.\n\n"
        "## Core Commands\n\n"
        "```bash\n"
        "# Overview of active/overdue counts, active timer, and Today's top three\n"
        "gsd status --json\n\n"
        "# List active matrix tasks (filter by --quadrant 1..4, --tag <t>, --search <q>, --view <id>, --saved, --all)\n"
        "gsd list --json\n"
        "gsd list --view overdue --json\n\n"
        "# Capture a new task\n"
        "gsd add \"Ship v0.2 release !! #release\" --due 2026-12-28 --time 14:00 --today --json\n"
        "gsd add \"Read RFC https://example.com/rfc #reading\" --saved --json\n\n"
        "# Inspect, complete, move, time, or delete a task (full id or unique 4+ char prefix)\n"
        "gsd show <id> --json\n"
        "gsd complete <id> --json\n"
        "gsd subtask <id> --add \"Update changelog\" --json\n"
        "gsd subtask <id> 1 --json\n"
        "gsd move <id> do-first --json\n"
        "gsd timer <id> --json\n"
        "gsd timer start <id> --json\n"
        "gsd timer stop [<id>] --json\n"
        "gsd today add <id> --json\n"
        "gsd delete <id> --json\n\n"
        "# Analytics & cross-platform JSON backup\n"
        "gsd stats --days 30 --json\n"
        "gsd export backup.json --json\n"
        "```\n\n"
        "## Guidelines\n\n"
        "- Always pass `--json` when parsing `gsd` output programmatically.\n"
        "- Never launch bare `gsd` or `gsd open` and wait on it in a non-interactive shell; it opens the GUI window.\n");
}

int run(const QStringList &rawArgs, QTextStream *outPtr, QTextStream *errPtr) {
    QTextStream stdOut(stdout, QIODevice::WriteOnly);
    QTextStream stdErr(stderr, QIODevice::WriteOnly);
    QTextStream &out = outPtr ? *outPtr : stdOut;
    QTextStream &err = errPtr ? *errPtr : stdErr;

    QString dataPath;
    bool json = false;
    bool askHelp = false;
    QStringList rest;

    for (int i = 0; i < rawArgs.size(); ++i) {
        const QString &a = rawArgs[i];
        if (a == QLatin1String("--data")) {
            if (i + 1 >= rawArgs.size())
                return fail(err, QStringLiteral("--data requires a file path"));
            dataPath = rawArgs[++i];
        } else if (a.startsWith(QLatin1String("--data="))) {
            dataPath = a.mid(7);
        } else if (a == QLatin1String("--json")) {
            json = true;
        } else if (a == QLatin1String("-h") || a == QLatin1String("--help")) {
            askHelp = true;
        } else {
            rest << a;
        }
    }

    const QString cmd = rest.isEmpty() ? QStringLiteral("help") : rest.first();
    const QStringList cmdArgs = rest.mid(1);

    if (cmd == QLatin1String("help") || (askHelp && cmd != QLatin1String("skill"))) {
        out << helpText();
        return 0;
    }

    if (cmd == QLatin1String("skill")) {
        if (askHelp) {
            out << "Usage: gsd skill [install] [--dir <agents-skills-dir>] [--claude-dir <claude-skills-dir>] [--json]\n";
            return 0;
        }
        bool doInstall = false;
        QString agentsDir = QDir::homePath() + QStringLiteral("/.agents/skills");
        QString claudeDir = QDir::homePath() + QStringLiteral("/.claude/skills");
        bool customDir = false;
        for (int i = 0; i < cmdArgs.size(); ++i) {
            const QString &a = cmdArgs[i];
            if (a == QLatin1String("install")) {
                doInstall = true;
            } else if (a == QLatin1String("--dir") && i + 1 < cmdArgs.size()) {
                agentsDir = cmdArgs[++i];
                customDir = true;
            } else if (a == QLatin1String("--claude-dir") && i + 1 < cmdArgs.size()) {
                claudeDir = cmdArgs[++i];
                customDir = true;
            } else {
                return fail(err, QStringLiteral("Unknown skill argument '%1'").arg(a));
            }
        }
        if (!doInstall) {
            if (json)
                writeJson(out, QJsonObject{{QStringLiteral("name"), QStringLiteral("gsd")},
                                           {QStringLiteral("skill"), skillMarkdown()}});
            else
                out << skillMarkdown();
            return 0;
        }
        const QString targetDir = QDir(agentsDir).filePath(QStringLiteral("gsd"));
        if (!QDir().mkpath(targetDir))
            return fail(err, QStringLiteral("Could not create directory '%1'").arg(targetDir));
        const QString skillFile = QDir(targetDir).filePath(QStringLiteral("SKILL.md"));
        QSaveFile outSkill(skillFile);
        outSkill.setDirectWriteFallback(false);
        const QByteArray bytes = skillMarkdown().toUtf8();
        if (!outSkill.open(QIODevice::WriteOnly) || outSkill.write(bytes) != bytes.size() || !outSkill.commit())
            return fail(err, QStringLiteral("Could not write '%1': %2").arg(skillFile, outSkill.errorString()));

        QString linkPath;
        if (QDir().mkpath(claudeDir)) {
            linkPath = QDir(claudeDir).filePath(QStringLiteral("gsd"));
            const QFileInfo existing(linkPath);
            if (existing.isSymLink() || existing.exists())
                QFile::remove(linkPath);
            const QString linkTarget =
                customDir ? QFileInfo(targetDir).absoluteFilePath() : QStringLiteral("../../.agents/skills/gsd");
            if (!QFile::link(linkTarget, linkPath))
                linkPath.clear();
        }
        if (json) {
            writeJson(out, QJsonObject{{QStringLiteral("installed"), true},
                                       {QStringLiteral("path"), QFileInfo(skillFile).absoluteFilePath()},
                                       {QStringLiteral("claudeLink"), linkPath}});
        } else {
            out << "Installed skill to " << QFileInfo(skillFile).absoluteFilePath();
            if (!linkPath.isEmpty())
                out << " (linked at " << linkPath << ")";
            out << '\n';
        }
        return 0;
    }

    if (dataPath.isEmpty())
        dataPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/gsd.sqlite");

    TaskStore store(dataPath);
    if (!store.isOpen())
        return fail(err, QStringLiteral("Could not open '%1': %2").arg(dataPath, store.error()));

    const QDateTime now = store.currentTime();
    const QTimeZone zone = store.timeZone();
    const QDate today = store.today();
    const TopThree::Picks topPicks = TopThree::todaysPicks(store.tasks(), now, zone);
    QHash<QString, int> todayRanks;
    for (int i = 0; i < topPicks.picks.size(); ++i)
        todayRanks.insert(topPicks.picks[i], i + 1);

    if (cmd == QLatin1String("status")) {
        int active = 0, completed = 0, overdue = 0, dueToday = 0, saved = 0, runningCount = 0;
        std::optional<Task> latestRunning;
        QDateTime latestStart;
        for (const Task &task : store.tasks()) {
            if (task.savedAt.isValid()) {
                ++saved;
                continue;
            }
            if (task.completed) {
                ++completed;
                continue;
            }
            ++active;
            if (task.dueDate.isValid()) {
                const QDate dueDay = DueTime::dateOf(task.dueDate, zone);
                if (dueDay < today)
                    ++overdue;
                else if (dueDay == today)
                    ++dueToday;
            }
            if (const auto since = TimeTracking::runningSince(task)) {
                ++runningCount;
                if (!latestStart.isValid() || *since > latestStart) {
                    latestStart = *since;
                    latestRunning = task;
                }
            }
        }
        const int sweepCount =
            WeeklySweep::cards(store.tasks(), now, Escalation::windowDaysForSetting(store.escalationWindow()), zone)
                .size();
        QJsonArray picksArr;
        for (int i = 0; i < topPicks.picks.size(); ++i) {
            const auto t = store.task(topPicks.picks[i]);
            if (!t)
                continue;
            const QDate dueDay = t->dueDate.isValid() ? DueTime::dateOf(t->dueDate, zone) : QDate();
            picksArr << QJsonObject{{QStringLiteral("id"), t->id},
                                    {QStringLiteral("title"), t->title},
                                    {QStringLiteral("quadrant"), static_cast<int>(t->quadrant())},
                                    {QStringLiteral("quadrantName"), quadrantTitle(t->quadrant())},
                                    {QStringLiteral("rank"), t->focusRank.value_or(i + 1)},
                                    {QStringLiteral("overdue"), dueDay.isValid() && dueDay < today},
                                    {QStringLiteral("dueToday"), dueDay.isValid() && dueDay == today},
                                    {QStringLiteral("timerRunning"), TimeTracking::runningSince(*t).has_value()}};
        }
        QJsonValue timerVal = QJsonValue::Null;
        if (latestRunning) {
            timerVal = QJsonObject{{QStringLiteral("id"), latestRunning->id},
                                   {QStringLiteral("title"), latestRunning->title},
                                   {QStringLiteral("quadrant"), static_cast<int>(latestRunning->quadrant())},
                                   {QStringLiteral("quadrantName"), quadrantTitle(latestRunning->quadrant())},
                                   {QStringLiteral("startedAtMs"), static_cast<double>(latestStart.toMSecsSinceEpoch())},
                                   {QStringLiteral("trackedMinutes"), TimeTracking::spent(*latestRunning)}};
        }
        const QJsonObject pinObj = QJsonDocument::fromJson(store.e2eePinJson().toUtf8()).object();
        const QJsonObject e2eeInfo{{QStringLiteral("pinned"), !pinObj.isEmpty()},
                                   {QStringLiteral("vaultUuid"), pinObj.value(QStringLiteral("vaultUuid")).toString()},
                                   {QStringLiteral("vaultVersion"), pinObj.value(QStringLiteral("vaultVersion")).toInt(0)},
                                   {QStringLiteral("keyVersion"), pinObj.value(QStringLiteral("keyVersion")).toInt(0)}};
        const QJsonObject summary{{QStringLiteral("active"), active},
                                  {QStringLiteral("completed"), completed},
                                  {QStringLiteral("overdue"), overdue},
                                  {QStringLiteral("dueToday"), dueToday},
                                  {QStringLiteral("saved"), saved},
                                  {QStringLiteral("archived"), static_cast<int>(store.archived().size())},
                                  {QStringLiteral("trashed"), static_cast<int>(store.trashed().size())},
                                  {QStringLiteral("sweepCandidates"), sweepCount},
                                  {QStringLiteral("runningTimerCount"), runningCount},
                                  {QStringLiteral("runningTimer"), timerVal},
                                  {QStringLiteral("todayPicks"), picksArr},
                                  {QStringLiteral("e2ee"), e2eeInfo}};
        if (json) {
            writeJson(out, summary);
        } else {
            out << "Active: " << active << "  Overdue: " << overdue << "  Due today: " << dueToday
                << "  Saved: " << saved << "  Today picks: " << picksArr.size() << "/3\n";
            if (latestRunning)
                out << "Timing: " << latestRunning->title << " (" << latestRunning->id << ")\n";
        }
        return 0;
    }

    if (cmd == QLatin1String("list")) {
        std::optional<Quadrant> filterQuad;
        QString filterTag;
        QString filterSearch;
        QString viewId;
        bool onlySaved = false;
        bool onlyArchived = false;
        bool onlyTrashed = false;
        bool includeCompleted = false;
        bool onlyCompleted = false;
        int limit = 0;

        for (int i = 0; i < cmdArgs.size(); ++i) {
            const QString &a = cmdArgs[i];
            if (a == QLatin1String("--quadrant") && i + 1 < cmdArgs.size()) {
                filterQuad = parseQuadrantSpec(cmdArgs[++i]);
                if (!filterQuad)
                    return fail(err, QStringLiteral("Invalid --quadrant (use 1..4 or do-first/schedule/delegate/eliminate)"));
            } else if (a == QLatin1String("--tag") && i + 1 < cmdArgs.size()) {
                filterTag = cmdArgs[++i].trimmed().toLower();
                if (filterTag.startsWith(QLatin1Char('#')))
                    filterTag.remove(0, 1);
            } else if (a == QLatin1String("--search") && i + 1 < cmdArgs.size()) {
                filterSearch = cmdArgs[++i].trimmed();
            } else if (a == QLatin1String("--view") && i + 1 < cmdArgs.size()) {
                viewId = cmdArgs[++i].trimmed();
            } else if (a == QLatin1String("--saved")) {
                onlySaved = true;
            } else if (a == QLatin1String("--archived")) {
                onlyArchived = true;
            } else if (a == QLatin1String("--trashed")) {
                onlyTrashed = true;
            } else if (a == QLatin1String("--all")) {
                includeCompleted = true;
            } else if (a == QLatin1String("--completed")) {
                includeCompleted = true;
                onlyCompleted = true;
            } else if (a == QLatin1String("--limit") && i + 1 < cmdArgs.size()) {
                limit = std::max(0, cmdArgs[++i].toInt());
            } else {
                return fail(err, QStringLiteral("Unknown list option '%1'").arg(a));
            }
        }

        if (onlyArchived || onlyTrashed) {
            QJsonArray rows;
            if (onlyArchived) {
                for (const ArchivedTask &row : store.archived()) {
                    QJsonObject item = taskToCliJson(row.task, store);
                    item[QStringLiteral("archivedAt")] = row.archivedAt.toUTC().toString(Qt::ISODateWithMs);
                    rows << item;
                }
            } else {
                for (const DeletedTask &row : store.trashed()) {
                    QJsonObject item = taskToCliJson(row.task, store);
                    item[QStringLiteral("deletedAt")] = row.deletedAt.toUTC().toString(Qt::ISODateWithMs);
                    rows << item;
                }
            }
            if (json) {
                writeJson(out, rows);
            } else {
                for (const QJsonValue &v : rows) {
                    const QJsonObject o = v.toObject();
                    out << o.value(QStringLiteral("id")).toString() << "  ["
                        << o.value(QStringLiteral("quadrantName")).toString() << "]  "
                        << o.value(QStringLiteral("title")).toString() << '\n';
                }
            }
            return 0;
        }

        QList<Task> matched;
        if (!viewId.isEmpty()) {
            std::optional<SmartView> chosen;
            for (const SmartView &v : SmartViews::builtIns() + store.customViews()) {
                if (v.id == viewId) {
                    chosen = v;
                    break;
                }
            }
            if (!chosen)
                return fail(err, QStringLiteral("Unknown smart view '%1'").arg(viewId));
            matched = SmartViews::list(chosen->criteria, store.tasks(), now, zone);
        } else {
            for (const Task &task : store.tasks()) {
                if (onlySaved) {
                    if (!task.savedAt.isValid())
                        continue;
                } else {
                    if (task.savedAt.isValid())
                        continue;
                    if (!includeCompleted && task.completed)
                        continue;
                    if (onlyCompleted && !task.completed)
                        continue;
                }
                matched << task;
            }
            std::sort(matched.begin(), matched.end(), matrixOrder);
        }

        QList<Task> filtered;
        for (const Task &task : matched) {
            if (filterQuad && task.quadrant() != *filterQuad)
                continue;
            if (!filterTag.isEmpty() && !task.tags.contains(filterTag))
                continue;
            if (!filterSearch.isEmpty()) {
                bool hit = task.title.contains(filterSearch, Qt::CaseInsensitive)
                           || task.description.contains(filterSearch, Qt::CaseInsensitive);
                for (const QString &t : task.tags)
                    hit = hit || t.contains(filterSearch, Qt::CaseInsensitive);
                for (const Subtask &s : task.subtasks)
                    hit = hit || s.title.contains(filterSearch, Qt::CaseInsensitive);
                if (!hit)
                    continue;
            }
            filtered << task;
            if (limit > 0 && filtered.size() >= limit)
                break;
        }

        if (json) {
            QJsonArray arr;
            for (const Task &task : filtered)
                arr << taskToCliJson(task, store, todayRanks);
            writeJson(out, arr);
        } else {
            for (const Task &task : filtered) {
                out << (task.completed ? "[x] " : "[ ] ") << task.id << "  ["
                    << (task.savedAt.isValid() ? QStringLiteral("Saved") : quadrantTitle(task.quadrant())) << "]  "
                    << task.title << '\n';
            }
        }
        return 0;
    }

    if (cmd == QLatin1String("show")) {
        if (cmdArgs.isEmpty())
            return fail(err, QStringLiteral("Usage: gsd show <id> [--json]"));
        QString errMsg;
        const QString id = resolveTaskId(store, cmdArgs.first(), &errMsg);
        if (id.isEmpty())
            return fail(err, errMsg);
        const Task task = *store.task(id);
        QJsonObject obj = taskToCliJson(task, store, todayRanks);
        QJsonArray blockingArr;
        for (const Task &w : DependencyGraph::blocking(store.tasks(), task))
            blockingArr << QJsonObject{{QStringLiteral("id"), w.id}, {QStringLiteral("title"), w.title}};
        obj[QStringLiteral("blocking")] = blockingArr;
        if (json) {
            writeJson(out, obj);
        } else {
            out << task.title << " (" << task.id << ")\n"
                << "Quadrant: " << (task.savedAt.isValid() ? QStringLiteral("Saved") : quadrantTitle(task.quadrant()))
                << "  Status: " << (task.completed ? "Completed" : "To do") << '\n';
            if (!task.description.isEmpty())
                out << "Note: " << task.description << '\n';
            if (!task.tags.isEmpty())
                out << "Tags: #" << task.tags.join(QStringLiteral(" #")) << '\n';
            for (int i = 0; i < task.subtasks.size(); ++i)
                out << "  " << (i + 1) << ". " << (task.subtasks[i].completed ? "[x] " : "[ ] ")
                    << task.subtasks[i].title << '\n';
        }
        return 0;
    }

    if (cmd == QLatin1String("add")) {
        std::optional<Quadrant> overrideQuad;
        QString dueText;
        QString timeText;
        QString noteText;
        QStringList subtaskTitles;
        std::optional<int> estimateMins;
        bool pickToday = false;
        bool asSaved = false;
        QStringList words;

        for (int i = 0; i < cmdArgs.size(); ++i) {
            const QString &a = cmdArgs[i];
            if (a == QLatin1String("--quadrant") && i + 1 < cmdArgs.size()) {
                overrideQuad = parseQuadrantSpec(cmdArgs[++i]);
                if (!overrideQuad)
                    return fail(err, QStringLiteral("Invalid --quadrant"));
            } else if (a == QLatin1String("--due") && i + 1 < cmdArgs.size()) {
                dueText = cmdArgs[++i].trimmed();
            } else if (a == QLatin1String("--time") && i + 1 < cmdArgs.size()) {
                timeText = cmdArgs[++i].trimmed();
            } else if (a == QLatin1String("--note") && i + 1 < cmdArgs.size()) {
                noteText = cmdArgs[++i].trimmed();
            } else if (a == QLatin1String("--subtask") && i + 1 < cmdArgs.size()) {
                const QString st = cmdArgs[++i].trimmed();
                if (!st.isEmpty())
                    subtaskTitles << st;
            } else if (a == QLatin1String("--estimate") && i + 1 < cmdArgs.size()) {
                bool ok = false;
                const int mins = cmdArgs[++i].toInt(&ok);
                if (!ok || mins < 1 || mins > 10080)
                    return fail(err, QStringLiteral("--estimate must be 1..10080 minutes"));
                estimateMins = mins;
            } else if (a == QLatin1String("--today")) {
                pickToday = true;
            } else if (a == QLatin1String("--saved")) {
                asSaved = true;
            } else if (a == QLatin1String("--")) {
                words << cmdArgs.mid(i + 1);
                break;
            } else if (a.startsWith(QLatin1Char('-'))) {
                return fail(err, QStringLiteral("Unknown add option '%1'").arg(a));
            } else {
                words << a;
            }
        }

        const ParsedCapture parsed = CaptureParser::parse(words.join(QLatin1Char(' ')));
        if (parsed.title.isEmpty())
            return fail(err, QStringLiteral("Task title cannot be empty"));
        if (parsed.title.size() > 80)
            return fail(err, QStringLiteral("Task title exceeds 80 characters"));

        Task draft;
        draft.title = parsed.title;
        if (overrideQuad) {
            draft.urgent = quadrantUrgent(*overrideQuad);
            draft.important = quadrantImportant(*overrideQuad);
        } else {
            draft.urgent = parsed.urgent;
            draft.important = parsed.important;
        }
        draft.tags = parsed.tags;
        QStringList descParts;
        if (!noteText.isEmpty())
            descParts << noteText;
        for (const QString &u : parsed.urls)
            if (!descParts.contains(u))
                descParts << u;
        draft.description = descParts.join(QLatin1Char('\n'));
        if (draft.description.size() > 600)
            return fail(err, QStringLiteral("Note exceeds 600 characters"));

        if (!dueText.isEmpty()) {
            const QDate d = QDate::fromString(dueText, Qt::ISODate);
            if (!d.isValid())
                return fail(err, QStringLiteral("Invalid --due date (expected YYYY-MM-DD)"));
            draft.dueDate = DueTime::onDate(QDateTime(), d, zone);
            if (!timeText.isEmpty()) {
                const QTime t = QTime::fromString(timeText, QStringLiteral("H:mm"));
                if (!t.isValid())
                    return fail(err, QStringLiteral("Invalid --time (expected HH:MM)"));
                draft.dueDate = DueTime::atTime(draft.dueDate, t, zone);
            }
        } else if (!timeText.isEmpty()) {
            return fail(err, QStringLiteral("--time requires --due"));
        }

        draft.estimatedMinutes = estimateMins;
        for (const QString &st : subtaskTitles)
            draft.subtasks << Subtask{newId(), st, false};
        if (asSaved)
            draft.savedAt = now;

        auto added = store.add(draft);
        if (!added)
            return fail(err, QStringLiteral("Task could not be saved (check validation limits)"));

        if (pickToday && !asSaved) {
            if (const auto rank = TopThree::nextRank(store.tasks(), store.currentTime(), zone)) {
                if (const auto focused = store.setFocus(added->id, TopThree::localDate(store.currentTime(), zone), rank))
                    added = focused;
            }
        }

        const TopThree::Picks updatedPicks = TopThree::todaysPicks(store.tasks(), store.currentTime(), zone);
        QHash<QString, int> updatedRanks;
        for (int i = 0; i < updatedPicks.picks.size(); ++i)
            updatedRanks.insert(updatedPicks.picks[i], i + 1);

        if (json)
            writeJson(out, taskToCliJson(*added, store, updatedRanks));
        else
            out << added->id << "  [" << (added->savedAt.isValid() ? QStringLiteral("Saved") : quadrantTitle(added->quadrant()))
                << "]  " << added->title << '\n';
        return 0;
    }

    if (cmd == QLatin1String("complete") || cmd == QLatin1String("done") || cmd == QLatin1String("uncomplete")) {
        bool undo = (cmd == QLatin1String("uncomplete"));
        bool afterDashDash = false;
        QString rawId;
        for (const QString &a : cmdArgs) {
            if (!afterDashDash && a == QLatin1String("--"))
                afterDashDash = true;
            else if (!afterDashDash && a == QLatin1String("--undo"))
                undo = true;
            else if (rawId.isEmpty())
                rawId = a;
            else
                return fail(err, QStringLiteral("Usage: gsd complete <id> [--undo] [--json]"));
        }
        QString errMsg;
        const QString id = resolveTaskId(store, rawId, &errMsg);
        if (id.isEmpty())
            return fail(err, errMsg);
        const auto existing = store.task(id);
        if (existing->savedAt.isValid())
            return fail(err, QStringLiteral("Saved items cannot be completed directly; move it to a quadrant first"));
        std::optional<Task> nextTask;
        const auto updated = existing->completed == !undo ? existing : store.setCompleted(id, !undo, &nextTask);
        if (!updated)
            return fail(err, QStringLiteral("Could not update completion state"));
        if (json) {
            QJsonObject res{{QStringLiteral("task"), taskToCliJson(*updated, store)}};
            if (nextTask)
                res[QStringLiteral("nextRecurringTask")] = taskToCliJson(*nextTask, store);
            writeJson(out, res);
        } else {
            out << (updated->completed ? "Completed: " : "Reopened: ") << updated->title << " (" << updated->id << ")\n";
            if (nextTask)
                out << "Next occurrence: " << nextTask->id << '\n';
        }
        return 0;
    }

    if (cmd == QLatin1String("subtask")) {
        if (cmdArgs.size() < 2)
            return fail(err, QStringLiteral("Usage: gsd subtask <task-id> <1-based-index|subtask-id|--add title> [--json]"));
        QString errMsg;
        const QString id = resolveTaskId(store, cmdArgs[0], &errMsg);
        if (id.isEmpty())
            return fail(err, errMsg);
        Task edited = *store.task(id);
        if (cmdArgs[1] == QLatin1String("--add")) {
            const QString title = cmdArgs.mid(2).join(QLatin1Char(' ')).trimmed();
            if (title.isEmpty() || title.size() > 100)
                return fail(err, QStringLiteral("Subtask title must be 1..100 characters"));
            if (edited.subtasks.size() >= 50)
                return fail(err, QStringLiteral("A task can have 50 subtasks at most"));
            edited.subtasks << Subtask{newId(), title, false};
        } else {
            const QString target = cmdArgs[1].trimmed();
            bool okIndex = false;
            const int idx1 = target.toInt(&okIndex);
            bool toggled = false;
            if (okIndex && idx1 >= 1 && idx1 <= edited.subtasks.size()) {
                edited.subtasks[idx1 - 1].completed = !edited.subtasks[idx1 - 1].completed;
                toggled = true;
            } else {
                for (Subtask &s : edited.subtasks) {
                    if (s.id == target) {
                        s.completed = !s.completed;
                        toggled = true;
                        break;
                    }
                }
            }
            if (!toggled)
                return fail(err, QStringLiteral("No subtask matching '%1'").arg(target));
        }
        const auto saved = store.update(edited);
        if (!saved)
            return fail(err, QStringLiteral("Could not update subtasks"));
        if (json)
            writeJson(out, taskToCliJson(*saved, store, todayRanks));
        else
            out << "Updated subtasks on " << saved->id << '\n';
        return 0;
    }

    if (cmd == QLatin1String("move") || cmd == QLatin1String("save")) {
        if (cmd == QLatin1String("save") && cmdArgs.isEmpty())
            return fail(err, QStringLiteral("Usage: gsd save <id> [--json]"));
        if (cmd == QLatin1String("move") && cmdArgs.size() < 2)
            return fail(err, QStringLiteral("Usage: gsd move <id> <1..4|do-first|schedule|delegate|eliminate|saved> [--due YYYY-MM-DD] [--json]"));
        QString errMsg;
        const QString id = resolveTaskId(store, cmdArgs[0], &errMsg);
        if (id.isEmpty())
            return fail(err, errMsg);
        const QString dest = cmd == QLatin1String("save") ? QStringLiteral("saved") : cmdArgs[1].trimmed().toLower();
        QDateTime optionalDue = store.task(id)->dueDate;
        for (int i = 2; i < cmdArgs.size(); ++i) {
            if (cmdArgs[i] == QLatin1String("--due") && i + 1 < cmdArgs.size()) {
                const QDate d = QDate::fromString(cmdArgs[++i], Qt::ISODate);
                if (!d.isValid())
                    return fail(err, QStringLiteral("Invalid --due date"));
                optionalDue = DueTime::onDate(optionalDue, d, zone);
            } else {
                return fail(err, QStringLiteral("Unknown move option '%1'").arg(cmdArgs[i]));
            }
        }
        std::optional<Task> updated;
        if (dest == QLatin1String("saved")) {
            const Task current = *store.task(id);
            if (SavedPlacement::refusal(current) == SavedPlacement::Refusal::Completed)
                return fail(err, QStringLiteral("Completed tasks cannot be moved to Saved"));
            if (SavedPlacement::refusal(current) == SavedPlacement::Refusal::TimerRunning)
                return fail(err, QStringLiteral("Stop the running timer before moving the task to Saved"));
            updated = current.savedAt.isValid() ? std::optional<Task>(current) : store.moveToSaved(id);
        } else {
            const auto q = parseQuadrantSpec(dest);
            if (!q)
                return fail(err, QStringLiteral("Unknown destination '%1'").arg(dest));
            const Task current = *store.task(id);
            if (current.savedAt.isValid()) {
                updated = store.returnToMatrix(id, *q, optionalDue);
            } else {
                Task copy = current;
                copy.urgent = quadrantUrgent(*q);
                copy.important = quadrantImportant(*q);
                copy.dueDate = optionalDue;
                updated = store.update(copy);
            }
        }
        if (!updated)
            return fail(err, QStringLiteral("Could not move task"));
        if (json)
            writeJson(out, taskToCliJson(*updated, store, todayRanks));
        else
            out << "Moved " << updated->id << " to "
                << (updated->savedAt.isValid() ? QStringLiteral("Saved") : quadrantTitle(updated->quadrant())) << '\n';
        return 0;
    }

    if (cmd == QLatin1String("timer")) {
        if (cmdArgs.isEmpty())
            return fail(err, QStringLiteral("Usage: gsd timer [start|stop|toggle] [<id>] [--json]"));
        QString mode = QStringLiteral("toggle");
        QString rawId;
        if (cmdArgs.first() == QLatin1String("start") || cmdArgs.first() == QLatin1String("stop")
            || cmdArgs.first() == QLatin1String("toggle")) {
            mode = cmdArgs.first();
            if (cmdArgs.size() >= 2)
                rawId = cmdArgs[1];
        } else {
            rawId = cmdArgs.first();
        }
        if (mode == QLatin1String("stop") && rawId.isEmpty()) {
            QJsonArray stoppedIds;
            for (const Task &t : QList<Task>(store.tasks())) {
                if (TimeTracking::runningSince(t).has_value()) {
                    if (store.stopTimer(t.id))
                        stoppedIds << t.id;
                }
            }
            if (json)
                writeJson(out, QJsonObject{{QStringLiteral("stoppedCount"), stoppedIds.size()},
                                           {QStringLiteral("stoppedIds"), stoppedIds}});
            else
                out << "Stopped " << stoppedIds.size() << " running timer(s)\n";
            return 0;
        }
        if (rawId.isEmpty())
            return fail(err, QStringLiteral("Usage: gsd timer %1 <id> [--json]").arg(mode));
        QString errMsg;
        const QString id = resolveTaskId(store, rawId, &errMsg);
        if (id.isEmpty())
            return fail(err, errMsg);
        const Task current = *store.task(id);
        const bool wasRunning = TimeTracking::runningSince(current).has_value();
        const bool wantRunning = mode == QLatin1String("start") ? true
                                 : mode == QLatin1String("stop") ? false
                                                                 : !wasRunning;
        std::optional<Task> updated = current;
        if (wantRunning != wasRunning)
            updated = wantRunning ? store.startTimer(id) : store.stopTimer(id);
        if (!updated)
            return fail(err, !wantRunning ? QStringLiteral("Could not stop timer")
                                          : QStringLiteral("Cannot start timer on a completed or Saved task"));
        if (json)
            writeJson(out, QJsonObject{{QStringLiteral("running"), wantRunning},
                                       {QStringLiteral("task"), taskToCliJson(*updated, store, todayRanks)}});
        else
            out << (wantRunning ? "Timer started: " : "Timer stopped: ") << updated->title << '\n';
        return 0;
    }

    if (cmd == QLatin1String("today")) {
        const QString todayKey = TopThree::localDate(now, zone);
        if (cmdArgs.isEmpty()) {
            QJsonArray picksArr;
            for (const QString &pid : topPicks.picks) {
                if (const auto t = store.task(pid))
                    picksArr << taskToCliJson(*t, store, todayRanks);
            }
            QJsonArray suggestArr;
            for (const QString &sid :
                 TopThree::suggest(store.tasks(), now, Escalation::windowDaysForSetting(store.escalationWindow()), zone)) {
                if (const auto t = store.task(sid))
                    suggestArr << taskToCliJson(*t, store, todayRanks);
            }
            if (json) {
                writeJson(out, QJsonObject{{QStringLiteral("date"), todayKey},
                                           {QStringLiteral("picks"), picksArr},
                                           {QStringLiteral("suggestions"), suggestArr}});
            } else {
                out << "Today (" << todayKey << "): " << picksArr.size() << "/3\n";
                for (int i = 0; i < picksArr.size(); ++i) {
                    const QJsonObject o = picksArr[i].toObject();
                    out << "  #" << (i + 1) << "  " << o.value(QStringLiteral("id")).toString() << "  "
                        << o.value(QStringLiteral("title")).toString() << '\n';
                }
            }
            return 0;
        }
        const QString sub = cmdArgs.first();
        if (sub == QLatin1String("clear")) {
            int cleared = 0;
            for (const QString &pid : topPicks.picks) {
                if (store.setFocus(pid, std::nullopt, std::nullopt))
                    ++cleared;
            }
            if (json)
                writeJson(out, QJsonObject{{QStringLiteral("cleared"), cleared}});
            else
                out << "Cleared " << cleared << " today pick(s)\n";
            return 0;
        }
        if ((sub == QLatin1String("add") || sub == QLatin1String("remove")) && cmdArgs.size() >= 2) {
            QString errMsg;
            const QString id = resolveTaskId(store, cmdArgs[1], &errMsg);
            if (id.isEmpty())
                return fail(err, errMsg);
            const Task t = *store.task(id);
            if (sub == QLatin1String("add")) {
                if (t.completed || t.savedAt.isValid())
                    return fail(err, QStringLiteral("Only active matrix tasks can be added to Today"));
                if (topPicks.picks.contains(id)) {
                    if (json)
                        writeJson(out, taskToCliJson(t, store, todayRanks));
                    return 0;
                }
                const auto rank = TopThree::nextRank(store.tasks(), now, zone);
                if (!rank)
                    return fail(err, QStringLiteral("Today already has 3 tasks"));
                const auto updated = store.setFocus(id, todayKey, rank);
                if (!updated)
                    return fail(err, QStringLiteral("Could not add task to Today"));
                todayRanks.insert(id, *rank);
                if (json)
                    writeJson(out, taskToCliJson(*updated, store, todayRanks));
                else
                    out << "Added to Today (#" << *rank << "): " << updated->title << '\n';
                return 0;
            }
            // remove
            QStringList remaining = topPicks.picks;
            remaining.removeAll(id);
            store.setFocus(id, std::nullopt, std::nullopt);
            for (int i = 0; i < remaining.size(); ++i)
                store.setFocus(remaining[i], todayKey, i + 1);
            if (json)
                writeJson(out, QJsonObject{{QStringLiteral("removed"), id},
                                           {QStringLiteral("remaining"), QJsonArray::fromStringList(remaining)}});
            else
                out << "Removed from Today: " << t.title << '\n';
            return 0;
        }
        return fail(err, QStringLiteral("Usage: gsd today [add <id>|remove <id>|clear] [--json]"));
    }

    if (cmd == QLatin1String("delete")) {
        if (cmdArgs.isEmpty())
            return fail(err, QStringLiteral("Usage: gsd delete <id> [--json]"));
        QString errMsg;
        const QString id = resolveTaskId(store, cmdArgs.first(), &errMsg);
        if (id.isEmpty())
            return fail(err, errMsg);
        const QString title = store.task(id)->title;
        if (!store.remove(id))
            return fail(err, QStringLiteral("Could not delete task"));
        if (json)
            writeJson(out, QJsonObject{{QStringLiteral("deleted"), true},
                                       {QStringLiteral("id"), id},
                                       {QStringLiteral("title"), title}});
        else
            out << "Moved to Trash: " << title << " (" << id << ")\n";
        return 0;
    }

    if (cmd == QLatin1String("stats")) {
        int days = 30;
        for (int i = 0; i < cmdArgs.size(); ++i) {
            if (cmdArgs[i] == QLatin1String("--days") && i + 1 < cmdArgs.size()) {
                days = cmdArgs[++i].toInt();
                if (days != 7 && days != 30 && days != 90)
                    return fail(err, QStringLiteral("--days must be 7, 30, or 90"));
            } else {
                return fail(err, QStringLiteral("Unknown stats option '%1'").arg(cmdArgs[i]));
            }
        }
        const Analytics::DashboardStats s = Analytics::compute(store.tasks(), days, now, zone);
        QJsonArray quads, tags, upcoming, last7;
        for (int i = 0; i < 4; ++i) {
            const auto &qs = s.quadrantStats[i];
            quads << QJsonObject{{QStringLiteral("quadrant"), quadrantIdName(qs.quadrant)},
                                 {QStringLiteral("active"), qs.active()},
                                 {QStringLiteral("completed"), qs.completed},
                                 {QStringLiteral("ratePercent"), Analytics::percentInt(qs.completionRate())},
                                 {QStringLiteral("trackedMinutes"), s.minutesByQuadrant[i]}};
        }
        for (const auto &ts : s.topTags) {
            tags << QJsonObject{{QStringLiteral("tag"), ts.tag},
                                {QStringLiteral("count"), ts.count},
                                {QStringLiteral("completed"), ts.completed}};
        }
        for (const Task &u : s.upcoming)
            upcoming << taskToCliJson(u, store, todayRanks);
        for (const bool d : s.last7Days)
            last7 << d;

        const QJsonObject obj{{QStringLiteral("windowDays"), days},
                              {QStringLiteral("active"), s.active},
                              {QStringLiteral("completed"), s.completed},
                              {QStringLiteral("ratePercent"), Analytics::percentInt(s.completionRate)},
                              {QStringLiteral("completedToday"), s.completedToday},
                              {QStringLiteral("completedThisWeek"), s.completedThisWeek},
                              {QStringLiteral("currentStreak"), s.currentStreak},
                              {QStringLiteral("longestStreak"), s.longestStreak},
                              {QStringLiteral("last7Days"), last7},
                              {QStringLiteral("trackedMinutes"), s.trackedTotalMinutes},
                              {QStringLiteral("estimatedMinutes"), s.estimatedTotalMinutes},
                              {QStringLiteral("overdueCount"), s.overdueCount},
                              {QStringLiteral("dueTodayCount"), s.dueTodayCount},
                              {QStringLiteral("dueThisWeekCount"), s.dueThisWeekCount},
                              {QStringLiteral("noDueDateCount"), s.noDueDateCount},
                              {QStringLiteral("quadrants"), quads},
                              {QStringLiteral("topTags"), tags},
                              {QStringLiteral("upcoming"), upcoming}};
        if (json) {
            writeJson(out, obj);
        } else {
            out << "Active: " << s.active << "  Completed: " << s.completed
                << " (" << Analytics::percentInt(s.completionRate) << "%)"
                << "  Streak: " << s.currentStreak << "d (best " << s.longestStreak << "d)"
                << "  Overdue: " << s.overdueCount << '\n';
        }
        return 0;
    }

    if (cmd == QLatin1String("export")) {
        const QString target = cmdArgs.isEmpty() ? QStringLiteral("-") : cmdArgs.first();
        const Backup b = store.backup();
        const QByteArray bytes = BackupFile::write(b, now);
        if (target == QLatin1String("-")) {
            out << QString::fromUtf8(bytes);
            if (!bytes.endsWith('\n'))
                out << '\n';
            return 0;
        }
        QSaveFile file(target);
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            return fail(err, QStringLiteral("Could not write backup '%1': %2").arg(target, file.errorString()));
        if (json) {
            writeJson(out, QJsonObject{{QStringLiteral("exported"), true},
                                       {QStringLiteral("path"), QFileInfo(target).absoluteFilePath()},
                                       {QStringLiteral("tasks"), static_cast<int>(b.tasks.size())},
                                       {QStringLiteral("bytes"), static_cast<qint64>(bytes.size())}});
        } else {
            out << "Exported " << b.tasks.size() << " task(s) to " << QFileInfo(target).absoluteFilePath() << '\n';
        }
        return 0;
    }

    if (cmd == QLatin1String("e2ee")) {
        const QString sub = cmdArgs.isEmpty() ? QStringLiteral("status") : cmdArgs.first();
        if (sub != QLatin1String("status"))
            return fail(err, QStringLiteral("Usage: gsd e2ee status [--json]"));
        const QJsonObject pinObj = QJsonDocument::fromJson(store.e2eePinJson().toUtf8()).object();
        const bool pinned = !pinObj.isEmpty();
        const QJsonObject info{{QStringLiteral("pinned"), pinned},
                               {QStringLiteral("vaultUuid"), pinObj.value(QStringLiteral("vaultUuid")).toString()},
                               {QStringLiteral("vaultVersion"), pinObj.value(QStringLiteral("vaultVersion")).toInt(0)},
                               {QStringLiteral("keyVersion"), pinObj.value(QStringLiteral("keyVersion")).toInt(0)},
                               {QStringLiteral("hasEncryptedCursor"), !store.encryptedSyncCursor().isEmpty()}};
        if (json) {
            writeJson(out, info);
        } else if (pinned) {
            out << "E2EE pinned: vault " << info.value(QStringLiteral("vaultUuid")).toString()
                << " (v" << info.value(QStringLiteral("vaultVersion")).toInt()
                << ", key v" << info.value(QStringLiteral("keyVersion")).toInt() << ")\n";
        } else {
            out << "E2EE: not pinned on this device\n";
        }
        return 0;
    }

    return fail(err, QStringLiteral("Unknown command '%1' (run `gsd help` for usage)").arg(cmd));
}

} // namespace Cli
