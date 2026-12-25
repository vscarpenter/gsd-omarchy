#pragma once

#include <QDateTime>
#include <QList>
#include <QTime>
#include <QTimeZone>
#include <optional>

#include "task.h"

// How this device reminds: whether it does at all, how long before the due
// time when a task does not say, and the hours it keeps quiet.
struct ReminderSettings {
    bool enabled = true;
    int defaultReminder = 15;
    // Both times or neither: an invalid QTime is quiet hours off.
    QTime quietStart;
    QTime quietEnd;

    // Quiet hours as two "HH:mm" texts. One that does not read turns them off.
    void setQuietHours(const QString &start, const QString &end);
};

namespace ReminderOffset {
// A task written before every write stored an offset may hold none, and
// then this device's default applies.
int effective(const Task &task, int defaultReminder);
}

namespace ReminderOptions {
// The offsets the editor offers, in minutes before the due time.
const QList<int> &presets();
// The presets, and an offset another app stored that is not one of them,
// in order: opening and saving a task never rewrites its offset.
QList<int> including(std::optional<int> stored);
}

// How an offset is said: at the due time, or so many minutes, hours or days
// before. 90 minutes stays 90 minutes, and 36 hours stays 36 hours.
struct ReminderLabel {
    enum Unit { AtTime, Minutes, Hours, Days };
    Unit unit = AtTime;
    int count = 0;
    static ReminderLabel of(int minutes);
};

namespace ReminderPlanner {
// The local hour an all-day task's reminder fires.
constexpr int allDayHour = 9;

// When to remind of a task, or nothing. A task with a time of day fires its
// offset before it. An all-day task fires at 09:00 on the due day, a day
// earlier for each whole day of offset. A snooze still running when that
// time comes is the time instead, even after a first reminder. Quiet hours
// put it off to their end, and a time that has passed fires nothing.
std::optional<QDateTime> fireTime(const Task &task, const ReminderSettings &settings, const QDateTime &now,
                                  const QTimeZone &zone);
}

namespace Snooze {
// The longest a task can be snoozed.
constexpr int maxDays = 365;
// The lengths offered, in minutes: 15 and 30 minutes, 1 and 3 hours,
// tomorrow, next week.
const QList<int> &presets();
}
