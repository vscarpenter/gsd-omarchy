#pragma once

#include <QDateTime>
#include <QList>
#include <QSet>
#include <QString>
#include <QTimeZone>
#include <optional>

#include "task.h"

// Weekly sweep: pure rules for reviewing active tasks that have gone quiet or
// need a date or quadrant decision. Pinned by tests/fixtures/cross-platform/sweep-corpus.json.
namespace WeeklySweep {

constexpr int staleDays = 14;
constexpr int savedDays = 30;
constexpr int entryDays = 7;

enum class Reason { Overdue, Escalating, Stale, Saved, UndatedSchedule };

struct Card {
    QString id;
    Reason reason = Reason::Overdue;
};

struct Reminder {
    bool enabled = false;
    int weekday = 7; // ISO weekday: 1 = Monday .. 7 = Sunday
    int hour = 9;
    int minute = 0;
};

QString reasonId(Reason reason);

QList<Card> cards(const QList<Task> &tasks, const QDateTime &now, std::optional<int> windowDays, const QTimeZone &zone);
bool entryShown(const QDateTime &lastSweptAt, int cardCount, const QDateTime &now, const QTimeZone &zone);
QDateTime nextReminder(const Reminder &reminder, const QDateTime &now, const QTimeZone &zone);

} // namespace WeeklySweep

// In-memory cursor for one sweep run: computed once on open, never reordered
// mid-run, skipping tasks that no longer qualify for any card.
class SweepSession {
public:
    SweepSession() = default;
    explicit SweepSession(QList<WeeklySweep::Card> cards) : m_cards(std::move(cards)) {}

    const QList<WeeklySweep::Card> &cards() const { return m_cards; }
    bool isFinished() const { return m_index >= m_cards.size(); }
    int index() const { return static_cast<int>(m_index); }
    int total() const { return static_cast<int>(m_cards.size()); }
    bool reachedEnd() const { return m_reachedEnd; }
    std::optional<WeeklySweep::Card> current() const;

    void advance();
    void settle(const QSet<QString> &qualifying);

    static bool offersTopThree(bool freeSlot) { return freeSlot; }

private:
    QList<WeeklySweep::Card> m_cards;
    qsizetype m_index = 0;
    bool m_reachedEnd = false;
};
