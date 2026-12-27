#pragma once

#include <QDate>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTimeZone>
#include <optional>
#include <utility>

#include "task.h"

// Which tasks may be moved to Saved: incomplete tasks with no running timer.
namespace SavedPlacement {

enum class Refusal { None, Completed, TimerRunning };

Refusal refusal(const Task &task);
bool canSave(const Task &task);

} // namespace SavedPlacement

// Today's top three picks: pure selection, conflict resolution, tidy writes,
// suggestions, carry-over, and wire/pull merge rules shared across GSD apps.
// Pinned by tests/fixtures/cross-platform/top-three-corpus.json.
namespace TopThree {

constexpr int maxPicks = 3;
constexpr int carryOverDays = 7;
constexpr int focusFirstReadContract = 4;
constexpr int savedAtFirstReadContract = 3;

using FocusPair = std::pair<std::optional<QString>, std::optional<int>>;

struct Picks {
    QStringList picks;
    QStringList overflow;
    bool needsTidy = false;
};

struct Write {
    QString id;
    std::optional<QString> focusDate;
    std::optional<int> focusRank;
};

struct CarryOver {
    std::optional<QString> fromDate;
    QStringList ids;
};

struct SyncRow {
    qint64 updatedAtMs = 0;
    std::optional<QString> focusDate;
    std::optional<int> focusRank;
    std::optional<qint64> savedAtMs;

    bool operator==(const SyncRow &other) const {
        return updatedAtMs == other.updatedAtMs && focusDate == other.focusDate && focusRank == other.focusRank
               && savedAtMs == other.savedAtMs;
    }
};

struct PullResult {
    QString action;
    bool conflict = false;
    std::optional<SyncRow> row;
};

QString localDate(const QDateTime &now, const QTimeZone &zone);
std::optional<QDate> parseStrictDate(const QString &text);
std::optional<int> daysBetween(const QString &earlier, const QString &later);

FocusPair validated(const std::optional<QString> &focusDate, const std::optional<int> &focusRank);
FocusPair fromWire(const std::optional<QString> &focusDate, const std::optional<double> &focusRank);
std::pair<QString, int> toWire(const std::optional<QString> &focusDate, const std::optional<int> &focusRank);
std::optional<std::pair<QString, int>> pushFocus(const FocusPair &payload, const std::optional<FocusPair> &current);

Picks todaysPicks(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone);
std::optional<int> nextRank(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone);
QList<Write> tidy(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone);
QStringList suggest(const QList<Task> &tasks, const QDateTime &now, std::optional<int> windowDays,
                    const QTimeZone &zone);
CarryOver carryOver(const QList<Task> &tasks, const QDateTime &now, const QTimeZone &zone);

PullResult pullMerge(std::optional<int> storedContract, bool tombstoned, const std::optional<SyncRow> &local,
                     const SyncRow &remote);

} // namespace TopThree
