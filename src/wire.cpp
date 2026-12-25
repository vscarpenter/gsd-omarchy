#include "wire.h"

#include "timetracking.h"

#include <QDate>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTimeZone>

namespace PbDates {

QDateTime parse(const QString &raw) {
    QString text = raw.trimmed();
    if (text.isEmpty())
        return {};
    const qsizetype space = text.indexOf(QLatin1Char(' '));
    if (space >= 0)
        text[space] = QLatin1Char('T');
    QDateTime date = QDateTime::fromString(text, Qt::ISODateWithMs);
    // With no zone given, the server means UTC.
    if (date.isValid() && date.timeSpec() == Qt::LocalTime)
        date = QDateTime::fromString(text + QLatin1Char('Z'), Qt::ISODateWithMs);
    return date.isValid() ? date.toUTC() : QDateTime();
}

QString formatWire(const QDateTime &date) {
    return date.isValid() ? date.toUTC().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzzZ")) : QString();
}

QString formatSpace(const QDateTime &date) {
    return date.toUTC().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzzZ"));
}

QString cursorAfter(const QDateTime &maxApplied) {
    return formatSpace(maxApplied.addSecs(-5));
}

} // namespace PbDates

namespace RemoteStamp {

namespace {
constexpr qint64 maxClockSkewMs = 5 * 60 * 1000;
}

bool isPastCeiling(const QDateTime &remote, const QDateTime &now) {
    return remote.toMSecsSinceEpoch() > now.toMSecsSinceEpoch() + maxClockSkewMs;
}

QDateTime capped(const QDateTime &remote, const QDateTime &now) {
    return isPastCeiling(remote, now)
               ? QDateTime::fromMSecsSinceEpoch(now.toMSecsSinceEpoch() + maxClockSkewMs, QTimeZone::UTC)
               : remote;
}

bool isNewer(const QDateTime &remote, qint64 thanMs, const QDateTime &now) {
    return !isPastCeiling(remote, now) && remote.toMSecsSinceEpoch() > thanMs;
}

QString guardedVersion(const QString &outgoing, const QString &expected) {
    return outgoing == expected ? PbDates::formatWire(PbDates::parse(expected).addMSecs(1)) : outgoing;
}

} // namespace RemoteStamp

namespace WireMapper {

QJsonObject push(const Task &task, const QString &deviceId, const QString &owner, int defaultReminder,
                 bool hasCurrentRow) {
    QJsonObject wire;
    wire["task_id"] = task.id;
    wire["owner"] = owner;
    wire["title"] = task.title;
    wire["description"] = task.description;
    wire["urgent"] = task.urgent;
    wire["important"] = task.important;
    wire["quadrant"] = quadrantId(task.quadrant());
    wire["due_date"] = PbDates::formatWire(task.dueDate);
    wire["completed_at"] = PbDates::formatWire(task.completedAt);
    wire["last_notification_at"] = PbDates::formatWire(task.lastNotificationAt);
    wire["snoozed_until"] = PbDates::formatWire(task.snoozedUntil);
    if (hasCurrentRow) {
        // An empty date is sent, since that is what clears it there.
        wire["saved_at"] = PbDates::formatWire(task.savedAt);
        const bool picked = task.focusDate && task.focusRank;
        wire["focus_date"] = picked ? *task.focusDate : QString();
        wire["focus_rank"] = picked ? *task.focusRank : 0;
    }
    wire["completed"] = task.completed;
    wire["recurrence"] = task.recurrence;
    wire["tags"] = QJsonArray::fromStringList(task.tags);
    QJsonArray subtasks;
    for (const Subtask &subtask : task.subtasks)
        subtasks << QJsonObject{{"id", subtask.id}, {"title", subtask.title}, {"completed", subtask.completed}};
    wire["subtasks"] = subtasks;
    wire["dependencies"] = QJsonArray::fromStringList(task.dependencies);
    wire["notification_enabled"] = task.notificationEnabled;
    wire["notification_sent"] = task.notificationSent;
    // Always a number: the server keeps none as 0, and 0 means "at the
    // due time".
    wire["notify_before"] = task.notifyBefore.value_or(defaultReminder);
    if (task.estimatedMinutes)
        wire["estimated_minutes"] = *task.estimatedMinutes;
    wire["time_spent"] = TimeTracking::spent(task);
    // The wire's entries are whole minutes with no end and no note; one
    // that still runs counts none.
    QJsonArray entries;
    for (const TimeEntry &entry : task.timeEntries) {
        const qint64 minutes = entry.endedAt.isValid()
                                   ? std::max<qint64>(0, (entry.endedAt.toMSecsSinceEpoch()
                                                          - entry.startedAt.toMSecsSinceEpoch()) / 60000)
                                   : 0;
        entries << QJsonObject{{"id", entry.id},
                               {"startedAt", PbDates::formatWire(entry.startedAt)},
                               {"minutes", static_cast<int>(minutes)}};
    }
    wire["time_entries"] = entries;
    wire["client_updated_at"] = PbDates::formatWire(task.updatedAt);
    wire["client_created_at"] = PbDates::formatWire(task.createdAt);
    wire["device_id"] = deviceId;
    return wire;
}

std::optional<Task> pull(const QJsonObject &wire, const Task *local) {
    const QString id = wire.value("task_id").toString();
    const QDateTime updatedAt = PbDates::parse(wire.value("client_updated_at").toString());
    if (id.size() < 4 || !updatedAt.isValid())
        return std::nullopt;
    Task task;
    task.id = id;
    task.title = wire.value("title").toString();
    task.description = wire.value("description").toString();
    task.urgent = wire.value("urgent").toBool();
    task.important = wire.value("important").toBool();
    task.completed = wire.value("completed").toBool();
    task.completedAt = PbDates::parse(wire.value("completed_at").toString());
    const QDateTime createdAt = PbDates::parse(wire.value("client_created_at").toString());
    task.createdAt = createdAt.isValid() ? createdAt : updatedAt;
    task.updatedAt = updatedAt;
    task.dueDate = PbDates::parse(wire.value("due_date").toString());
    const QString recurrence = wire.value("recurrence").toString();
    task.recurrence = (recurrence == QLatin1String("daily") || recurrence == QLatin1String("weekly")
                       || recurrence == QLatin1String("monthly"))
                          ? recurrence
                          : QStringLiteral("none");
    for (const QJsonValue &tag : wire.value("tags").toArray())
        if (tag.isString())
            task.tags << tag.toString();
    for (const QJsonValue &row : wire.value("subtasks").toArray()) {
        const QJsonObject subtask = row.toObject();
        task.subtasks << Subtask{subtask.value("id").toString(), subtask.value("title").toString(),
                                 subtask.value("completed").toBool()};
    }
    for (const QJsonValue &dependency : wire.value("dependencies").toArray())
        if (dependency.isString())
            task.dependencies << dependency.toString();
    if (local)
        task.parentTaskId = local->parentTaskId;
    if (wire.value("notify_before").isDouble())
        task.notifyBefore = wire.value("notify_before").toInt();
    task.notificationEnabled = wire.value("notification_enabled").toBool(true);
    // This device's reminder state stays, unless the due date moved: a
    // new due date is a new reminder, and one already shown for the old
    // date would otherwise hide it.
    const bool sameDue = local && local->dueDate.isValid() == task.dueDate.isValid()
                         && (!task.dueDate.isValid()
                             || local->dueDate.toMSecsSinceEpoch() == task.dueDate.toMSecsSinceEpoch());
    if (sameDue) {
        task.notificationSent = local->notificationSent;
        task.lastNotificationAt = local->lastNotificationAt;
        task.snoozedUntil = local->snoozedUntil;
    }
    // The server keeps no number as 0, so 0 minutes is no estimate.
    if (const int estimate = wire.value("estimated_minutes").toInt(); estimate != 0)
        task.estimatedMinutes = estimate;
    if (local) {
        task.timeEntries = local->timeEntries;
    } else {
        int nameless = 0;
        for (const QJsonValue &row : wire.value("time_entries").toArray()) {
            const QJsonObject entry = row.toObject();
            TimeEntry made;
            made.id = entry.value("id").toString();
            if (made.id.isEmpty())
                made.id = QStringLiteral("wire%1").arg(++nameless);
            const QDateTime started = PbDates::parse(entry.value("startedAt").toString());
            made.startedAt = started.isValid() ? started : QDateTime::fromMSecsSinceEpoch(0, QTimeZone::UTC);
            made.endedAt = made.startedAt.addSecs(static_cast<qint64>(entry.value("minutes").toInt()) * 60);
            task.timeEntries << made;
        }
    }
    task.savedAt = PbDates::parse(wire.value("saved_at").toString());
    // Only a real date with a whole rank from 1 to 3 is a pick.
    static const QRegularExpression dateShape(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
    const QString focusDate = wire.value("focus_date").toString();
    const QJsonValue rank = wire.value("focus_rank");
    if (rank.isDouble() && rank.toDouble() == rank.toInt() && rank.toInt() >= 1 && rank.toInt() <= 3
        && dateShape.match(focusDate).hasMatch() && QDate::fromString(focusDate, Qt::ISODate).isValid()) {
        task.focusDate = focusDate;
        task.focusRank = rank.toInt();
    }
    // Returned to the matrix on another device: the reminders start over,
    // as they do when it is returned here.
    if (local && local->savedAt.isValid() && !task.savedAt.isValid()) {
        task.notificationSent = false;
        task.lastNotificationAt = {};
        task.snoozedUntil = {};
    }
    return task;
}

} // namespace WireMapper
