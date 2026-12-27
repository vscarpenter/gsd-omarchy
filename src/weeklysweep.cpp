#include "weeklysweep.h"

#include "escalation.h"

#include <algorithm>

namespace WeeklySweep {

namespace {

std::optional<int> daysAgo(const QDateTime &date, const QDateTime &now, const QTimeZone &zone) {
    if (!date.isValid())
        return std::nullopt;
    return static_cast<int>(date.toTimeZone(zone).date().daysTo(now.toTimeZone(zone).date()));
}

QDateTime instantFromWallClock(qint64 wallSecs, const QTimeZone &zone) {
    const int before = zone.offsetFromUtc(QDateTime::fromSecsSinceEpoch(wallSecs - 86400, QTimeZone::UTC));
    const int after = zone.offsetFromUtc(QDateTime::fromSecsSinceEpoch(wallSecs + 86400, QTimeZone::UTC));
    QList<int> offsets{before};
    if (after != before)
        offsets << after;

    std::optional<qint64> bestMs;
    for (int offset : offsets) {
        const qint64 candSecs = wallSecs - offset;
        const QDateTime cand = QDateTime::fromMSecsSinceEpoch(candSecs * 1000, QTimeZone::UTC);
        if (zone.offsetFromUtc(cand) == static_cast<int>(wallSecs - candSecs)) {
            const qint64 ms = cand.toMSecsSinceEpoch();
            if (!bestMs.has_value() || ms < *bestMs)
                bestMs = ms;
        }
    }
    if (bestMs.has_value())
        return QDateTime::fromMSecsSinceEpoch(*bestMs, QTimeZone::UTC);
    return QDateTime::fromMSecsSinceEpoch((wallSecs - before) * 1000, QTimeZone::UTC);
}

} // namespace

QString reasonId(Reason reason) {
    switch (reason) {
    case Reason::Overdue:
        return QStringLiteral("overdue");
    case Reason::Escalating:
        return QStringLiteral("escalating");
    case Reason::Stale:
        return QStringLiteral("stale");
    case Reason::Saved:
        return QStringLiteral("saved");
    case Reason::UndatedSchedule:
        return QStringLiteral("undated-schedule");
    }
    return QStringLiteral("overdue");
}

QList<Card> cards(const QList<Task> &tasks, const QDateTime &now, std::optional<int> windowDays,
                  const QTimeZone &zone) {
    QList<Task> overdue, escalating, stale, saved, undated;
    for (const Task &task : tasks) {
        if (task.completed)
            continue;
        const Escalation::Result esc = Escalation::evaluate(task, now, windowDays, zone);
        if (task.savedAt.isValid()) {
            const auto age = daysAgo(task.savedAt, now, zone);
            if (age.has_value() && *age >= savedDays)
                saved << task;
        } else if (esc.daysUntilDue.has_value() && *esc.daysUntilDue < 0) {
            overdue << task;
        } else if (esc.escalating && esc.reason == Escalation::Reason::DueSoon) {
            escalating << task;
        } else if (const auto age = daysAgo(task.updatedAt, now, zone); age.has_value() && *age >= staleDays) {
            stale << task;
        } else if (task.important && !task.urgent && !task.dueDate.isValid()) {
            undated << task;
        }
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
    const auto byStale = [](const Task &a, const Task &b) {
        const bool q4A = !a.urgent && !a.important;
        const bool q4B = !b.urgent && !b.important;
        if (q4A != q4B)
            return q4A;
        const qint64 ua = a.updatedAt.toMSecsSinceEpoch();
        const qint64 ub = b.updatedAt.toMSecsSinceEpoch();
        if (ua != ub)
            return ua < ub;
        return a.id < b.id;
    };
    const auto bySaved = [](const Task &a, const Task &b) {
        const qint64 sa = a.savedAt.toMSecsSinceEpoch();
        const qint64 sb = b.savedAt.toMSecsSinceEpoch();
        return sa != sb ? sa < sb : a.id < b.id;
    };
    const auto byCreated = [](const Task &a, const Task &b) {
        const qint64 ca = a.createdAt.toMSecsSinceEpoch();
        const qint64 cb = b.createdAt.toMSecsSinceEpoch();
        return ca != cb ? ca < cb : a.id < b.id;
    };

    std::sort(overdue.begin(), overdue.end(), byDue);
    std::sort(escalating.begin(), escalating.end(), byDue);
    std::sort(stale.begin(), stale.end(), byStale);
    std::sort(saved.begin(), saved.end(), bySaved);
    std::sort(undated.begin(), undated.end(), byCreated);

    QList<Card> out;
    for (const Task &t : overdue)
        out << Card{t.id, Reason::Overdue};
    for (const Task &t : escalating)
        out << Card{t.id, Reason::Escalating};
    for (const Task &t : stale)
        out << Card{t.id, Reason::Stale};
    for (const Task &t : saved)
        out << Card{t.id, Reason::Saved};
    for (const Task &t : undated)
        out << Card{t.id, Reason::UndatedSchedule};
    return out;
}

bool entryShown(const QDateTime &lastSweptAt, int cardCount, const QDateTime &now, const QTimeZone &zone) {
    if (cardCount <= 0)
        return false;
    if (!lastSweptAt.isValid())
        return true;
    return daysAgo(lastSweptAt, now, zone).value_or(0) >= entryDays;
}

QDateTime nextReminder(const Reminder &reminder, const QDateTime &now, const QTimeZone &zone) {
    if (!reminder.enabled)
        return {};
    const QDate todayLocal = now.toTimeZone(zone).date();
    const qint64 todayCivilSecs = QDateTime(todayLocal, QTime(0, 0), QTimeZone::UTC).toSecsSinceEpoch();
    for (int offset = 0; offset <= 7; ++offset) {
        const QDate civil = todayLocal.addDays(offset);
        if (civil.dayOfWeek() != reminder.weekday)
            continue;
        const qint64 wall = todayCivilSecs + qint64(offset) * 86400 + qint64(reminder.hour) * 3600
                            + qint64(reminder.minute) * 60;
        const QDateTime fire = instantFromWallClock(wall, zone);
        if (fire.toMSecsSinceEpoch() > now.toMSecsSinceEpoch())
            return fire;
    }
    return {};
}

} // namespace WeeklySweep

std::optional<WeeklySweep::Card> SweepSession::current() const {
    if (isFinished())
        return std::nullopt;
    return m_cards[m_index];
}

void SweepSession::advance() {
    if (isFinished())
        return;
    ++m_index;
    if (isFinished())
        m_reachedEnd = true;
}

void SweepSession::settle(const QSet<QString> &qualifying) {
    while (!isFinished() && !qualifying.contains(m_cards[m_index].id))
        advance();
}
