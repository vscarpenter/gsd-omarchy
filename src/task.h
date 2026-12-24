#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

// The task record every GSD client shares. The field names and JSON shape
// are the cross-platform contract (the web app's lib/schema.ts, GSDKit's
// Task, Android's Task.kt), so a backup written here reads everywhere.

// The four quadrants in display order. Never stored: always derived from the
// urgent and important flags.
enum class Quadrant { DoFirst, Schedule, Delegate, Eliminate };

Quadrant quadrantFor(bool urgent, bool important);
QString quadrantId(Quadrant quadrant);
bool quadrantUrgent(Quadrant quadrant);
bool quadrantImportant(Quadrant quadrant);

struct Subtask {
    QString id;
    QString title;
    bool completed = false;
};

struct TimeEntry {
    QString id;
    QDateTime startedAt;
    QDateTime endedAt; // invalid while the timer runs
    std::optional<QString> notes;
};

struct Task {
    QString id;
    QString title;
    QString description;
    bool urgent = false;
    bool important = false;
    bool completed = false;
    // An invalid QDateTime is an unset date; it is left out of the JSON.
    QDateTime completedAt;
    QDateTime createdAt;
    QDateTime updatedAt;
    QDateTime dueDate;
    QString recurrence = QStringLiteral("none");
    QStringList tags;
    QList<Subtask> subtasks;
    QStringList dependencies;
    std::optional<QString> parentTaskId;
    std::optional<int> notifyBefore;
    bool notificationEnabled = true;
    bool notificationSent = false;
    QDateTime lastNotificationAt;
    QDateTime snoozedUntil;
    std::optional<int> estimatedMinutes;
    QList<TimeEntry> timeEntries;
    QDateTime savedAt;
    std::optional<QString> focusDate;
    std::optional<int> focusRank;

    Quadrant quadrant() const { return quadrantFor(urgent, important); }

    QJsonObject toJson() const;
    // Nothing when a required field is missing or has the wrong type; the
    // caller skips and counts such a row, and never aborts a batch for it.
    static std::optional<Task> fromJson(const QJsonObject &json);
};

// ISO-8601 in UTC with milliseconds and a Z, as every client writes dates.
QString isoDate(const QDateTime &date);
// Invalid unless the text is a full date and time with a zone or offset.
QDateTime parseIsoDate(const QString &text);

// IDs are made here and never re-issued: the nanoid alphabet, uniformly random.
QString newId(int length = 21);

namespace TaskValidator {
// Trims, lowercases, drops empties and repeats.
QStringList normalizeTags(const QStringList &raw);
// What the user typed, checked against the shared limits. Returns the
// untranslated reason when a limit is broken, and an empty string otherwise.
QString problem(const Task &task);
} // namespace TaskValidator
