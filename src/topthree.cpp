#include "topthree.h"

#include "escalation.h"
#include "timetracking.h"

#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>

namespace SavedPlacement {

Refusal refusal(const Task &task) {
    if (task.completed)
        return Refusal::Completed;
    if (TimeTracking::runningSince(task).has_value())
        return Refusal::TimerRunning;
    return Refusal::None;
}

bool canSave(const Task &task) {
    return refusal(task) == Refusal::None;
}

} // namespace SavedPlacement

namespace TopThree {

namespace {

bool isEligible(const Task &task) {
    return !task.completed && !task.savedAt.isValid();
}

QList<Task> orderedOnDate(const QList<Task> &tasks, const QString &date) {
    QList<Task> list;
    for (const Task &task : tasks) {
        if (!isEligible(task) || !task.focusDate.has_value() || *task.focusDate != date || !task.focusRank.has_value())
            continue;
        if (*task.focusRank < 1 || *task.focusRank > maxPicks)
            continue;
        list << task;
    }
    std::sort(list.begin(), list.end(), [](const Task &a, const Task &b) {
        const int rankA = a.focusRank.value_or(0);
        const int rankB = b.focusRank.value_or(0);
        if (rankA != rankB)
            return rankA < rankB;
        const qint64 upA = a.updatedAt.toMSecsSinceEpoch();
        const qint64 upB = b.updatedAt.toMSecsSinceEpoch();
        if (upA != upB)
            return upA > upB;
        return a.id < b.id;
    });
    return list;
}

} // namespace

QString localDate(const QDateTime &now, const QTimeZone &zone) {
    const QDate d = now.toTimeZone(zone).date();
    return QString::asprintf("%04d-%02d-%02d", d.year(), d.month(), d.day());
}

std::optional<QDate> parseStrictDate(const QString &text) {
    if (text.size() != 10 || text[4] != QLatin1Char('-') || text[7] != QLatin1Char('-'))
        return std::nullopt;
    for (int i = 0; i < 10; ++i) {
        if (i == 4 || i == 7)
            continue;
        const ushort ch = text[i].unicode();
        if (ch < '0' || ch > '9')
            return std::nullopt;
    }
    const int y = text.mid(0, 4).toInt();
    const int m = text.mid(5, 2).toInt();
    const int d = text.mid(8, 2).toInt();
    const QDate parsed(y, m, d);
    if (!parsed.isValid() || parsed.year() != y || parsed.month() != m || parsed.day() != d)
        return std::nullopt;
    return parsed;
}

std::optional<int> daysBetween(const QString &earlier, const QString &later) {
    const auto a = parseStrictDate(earlier);
    const auto b = parseStrictDate(later);
    if (!a.has_value() || !b.has_value())
        return std::nullopt;
    return static_cast<int>(a->daysTo(*b));
}

FocusPair validated(const std::optional<QString> &focusDate, const std::optional<int> &focusRank) {
    if (!focusDate.has_value() || !focusRank.has_value())
        return {std::nullopt, std::nullopt};
    if (*focusRank < 1 || *focusRank > maxPicks || !parseStrictDate(*focusDate).has_value())
        return {std::nullopt, std::nullopt};
    return {focusDate, focusRank};
}

FocusPair fromWire(const std::optional<QString> &focusDate, const std::optional<double> &focusRank) {
    if (!focusRank.has_value() || !std::isfinite(*focusRank) || std::floor(*focusRank) != *focusRank)
        return {std::nullopt, std::nullopt};
    if (*focusRank < static_cast<double>(std::numeric_limits<int>::min())
        || *focusRank > static_cast<double>(std::numeric_limits<int>::max())) {
        return {std::nullopt, std::nullopt};
    }
    return validated(focusDate, static_cast<int>(*focusRank));
}

std::pair<QString, int> toWire(const std::optional<QString> &focusDate, const std::optional<int> &focusRank) {
    const FocusPair pair = validated(focusDate, focusRank);
    return {pair.first.value_or(QString()), pair.second.value_or(0)};
}

std::optional<std::pair<QString, int>> pushFocus(const FocusPair &payload, const std::optional<FocusPair> &current) {
    Q_UNUSED(payload);
    if (!current.has_value())
        return std::nullopt;
    return toWire(current->first, current->second);
}

Picks todaysPicks(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone) {
    const QList<Task> list = orderedOnDate(tasks, localDate(now, zone));
    Picks out;
    QSet<int> uniqueRanks;
    int rankCount = 0;
    for (int i = 0; i < list.size(); ++i) {
        if (i < maxPicks)
            out.picks << list[i].id;
        else
            out.overflow << list[i].id;
        if (list[i].focusRank.has_value()) {
            uniqueRanks.insert(*list[i].focusRank);
            ++rankCount;
        }
    }
    out.needsTidy = list.size() > maxPicks || uniqueRanks.size() < rankCount;
    return out;
}

std::optional<int> nextRank(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone) {
    QSet<int> used;
    for (const Task &task : orderedOnDate(tasks, localDate(now, zone))) {
        if (task.focusRank.has_value())
            used.insert(*task.focusRank);
    }
    for (int r = 1; r <= maxPicks; ++r) {
        if (!used.contains(r))
            return r;
    }
    return std::nullopt;
}

QList<Write> tidy(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone) {
    if (!todaysPicks(tasks, now, zone).needsTidy)
        return {};
    const QString today = localDate(now, zone);
    const QList<Task> list = orderedOnDate(tasks, today);
    QList<Write> writes;
    for (int i = 0; i < list.size(); ++i) {
        if (i >= maxPicks) {
            writes << Write{list[i].id, std::nullopt, std::nullopt};
        } else if (list[i].focusRank != i + 1) {
            writes << Write{list[i].id, today, i + 1};
        }
    }
    return writes;
}

QStringList suggest(const QList<Task> &tasks, const QDateTime &now, std::optional<int> windowDays,
                    const QTimeZone &zone) {
    const QStringList current = todaysPicks(tasks, now, zone).picks;
    const QSet<QString> picked(current.begin(), current.end());
    QList<Task> overdue, escalating, dated, undated;
    for (const Task &task : tasks) {
        if (!isEligible(task) || picked.contains(task.id))
            continue;
        const Escalation::Result esc = Escalation::evaluate(task, now, windowDays, zone);
        const bool isQ1 = task.urgent && task.important;
        if (isQ1 && esc.daysUntilDue.has_value() && *esc.daysUntilDue < 0)
            overdue << task;
        else if (esc.escalating)
            escalating << task;
        else if (isQ1 && task.dueDate.isValid())
            dated << task;
        else if (isQ1)
            undated << task;
    }
    const auto byDue = [](const Task &a, const Task &b) {
        if (a.dueDate.isValid() != b.dueDate.isValid())
            return a.dueDate.isValid();
        if (a.dueDate.isValid()) {
            const qint64 da = a.dueDate.toMSecsSinceEpoch();
            const qint64 db = b.dueDate.toMSecsSinceEpoch();
            if (da != db)
                return da < db;
        }
        if (a.important != b.important)
            return a.important;
        return a.id < b.id;
    };
    const auto byAge = [](const Task &a, const Task &b) {
        const qint64 ca = a.createdAt.toMSecsSinceEpoch();
        const qint64 cb = b.createdAt.toMSecsSinceEpoch();
        return ca != cb ? ca < cb : a.id < b.id;
    };
    std::sort(overdue.begin(), overdue.end(), byDue);
    std::sort(escalating.begin(), escalating.end(), byDue);
    std::sort(dated.begin(), dated.end(), byDue);
    std::sort(undated.begin(), undated.end(), byAge);

    QStringList ids;
    for (const Task &t : overdue)
        ids << t.id;
    for (const Task &t : escalating)
        ids << t.id;
    for (const Task &t : dated)
        ids << t.id;
    for (const Task &t : undated)
        ids << t.id;
    return ids;
}

CarryOver carryOver(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone) {
    const QString today = localDate(now, zone);
    std::optional<QString> latest;
    for (const Task &task : tasks) {
        if (!isEligible(task) || !task.focusDate.has_value() || !task.focusRank.has_value())
            continue;
        if (*task.focusRank < 1 || *task.focusRank > maxPicks)
            continue;
        const auto back = daysBetween(*task.focusDate, today);
        if (!back.has_value() || *back < 1 || *back > carryOverDays)
            continue;
        if (!latest.has_value() || *task.focusDate > *latest)
            latest = *task.focusDate;
    }
    if (!latest.has_value())
        return {};
    QStringList ids;
    const QList<Task> list = orderedOnDate(tasks, *latest);
    for (int i = 0; i < std::min<qsizetype>(maxPicks, list.size()); ++i)
        ids << list[i].id;
    return {*latest, ids};
}

PullResult pullMerge(std::optional<int> storedContract, bool tombstoned, const std::optional<SyncRow> &local,
                     const SyncRow &remote) {
    if (!local.has_value()) {
        if (tombstoned)
            return {QStringLiteral("none"), false, std::nullopt};
        return {QStringLiteral("insert"), false, remote};
    }
    if (remote.updatedAtMs > local->updatedAtMs)
        return {QStringLiteral("take-remote"), true, remote};

    const int stored = storedContract.value_or(0);
    const bool copyFocus = stored < focusFirstReadContract && !local->focusDate.has_value()
                           && remote.focusDate.has_value();
    const bool copySaved = stored < savedAtFirstReadContract && !local->savedAtMs.has_value()
                           && remote.savedAtMs.has_value();
    if (!copyFocus && !copySaved)
        return {QStringLiteral("none"), false, *local};
    if (remote.updatedAtMs == local->updatedAtMs)
        return {QStringLiteral("take-remote"), false, remote};

    SyncRow merged = *local;
    if (copyFocus) {
        merged.focusDate = remote.focusDate;
        merged.focusRank = remote.focusRank;
    }
    if (copySaved)
        merged.savedAtMs = remote.savedAtMs;
    return {QStringLiteral("copy-fields"), false, merged};
}

} // namespace TopThree
