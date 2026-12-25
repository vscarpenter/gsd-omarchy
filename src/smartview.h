#pragma once

#include "task.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <QTimeZone>
#include <optional>

// What a smart view asks of a task. Everything that is set must hold. The
// rules, the built-in views and the order of a list are the ones every GSD
// app goes by.
struct FilterCriteria {
    enum class Status { All, Active, Completed };

    QStringList quadrants; // quadrant ids; none means every quadrant
    Status status = Status::All;
    QStringList tags; // the task must have all of them
    QDateTime dueFrom; // inclusive bounds; invalid means open
    QDateTime dueUntil;
    bool overdue = false;
    bool dueToday = false;
    bool dueThisWeek = false;
    bool noDueDate = false;
    QStringList recurrence; // "none", "daily", "weekly", "monthly"; none means any
    bool recentlyAdded = false;
    bool recentlyCompleted = false;
    bool readyToWork = false;
    QString searchQuery;

    // `allTasks` is every task, for whether a blocker is still to do. A task
    // saved for later matches nothing.
    bool matches(const Task &task, const QList<Task> &allTasks, const QDateTime &now, const QTimeZone &zone) const;

    static FilterCriteria fromJson(const QJsonObject &json);
    QJsonObject toJson() const;
};

struct SmartView {
    QString id;
    QString name;
    QString icon;
    FilterCriteria criteria;
    bool builtIn = false;
    QDateTime createdAt;
    QDateTime updatedAt;
    // What else a custom view came with, such as the web's description,
    // kept so that it goes back out as it came.
    QJsonObject rest;

    QJsonObject toJson() const;
};

namespace SmartViews {

// The nine that are always there, with their fixed ids. Their names are
// English here; the window says them in the user's language.
QList<SmartView> builtIns();

// A custom view as a backup or the store holds it, or nothing when it
// does not read, says it is built in, or breaks a limit.
std::optional<SmartView> read(const QJsonObject &json);

// The most custom views kept and written, and the most that are pinned.
constexpr int maxViews = 100;
constexpr int maxPinned = 5;
// The longest name the editor takes; a backup may bring one of 80.
constexpr int maxNameTyped = 60;

// The tasks of a view, in the order every filtered list has: completed
// ones by when they were completed, newest first; others by due date,
// dated before undated; ties by when they were made, newest first.
QList<Task> list(const FilterCriteria &criteria, const QList<Task> &allTasks, const QDateTime &now,
                 const QTimeZone &zone);

} // namespace SmartViews
