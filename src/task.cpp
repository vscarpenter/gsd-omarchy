#include "task.h"

#include "timetracking.h"

#include <QJsonArray>
#include <QRandomGenerator>
#include <QTimeZone>

Quadrant quadrantFor(bool urgent, bool important) {
    if (urgent && important)
        return Quadrant::DoFirst;
    if (important)
        return Quadrant::Schedule;
    return urgent ? Quadrant::Delegate : Quadrant::Eliminate;
}

QString quadrantId(Quadrant quadrant) {
    switch (quadrant) {
    case Quadrant::DoFirst:
        return QStringLiteral("urgent-important");
    case Quadrant::Schedule:
        return QStringLiteral("not-urgent-important");
    case Quadrant::Delegate:
        return QStringLiteral("urgent-not-important");
    case Quadrant::Eliminate:
        break;
    }
    return QStringLiteral("not-urgent-not-important");
}

bool quadrantUrgent(Quadrant quadrant) {
    return quadrant == Quadrant::DoFirst || quadrant == Quadrant::Delegate;
}

bool quadrantImportant(Quadrant quadrant) {
    return quadrant == Quadrant::DoFirst || quadrant == Quadrant::Schedule;
}

QString isoDate(const QDateTime &date) {
    return date.toUTC().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss.zzz")) + QLatin1Char('Z');
}

QDateTime parseIsoDate(const QString &text) {
    // A date with no zone would mean a different instant on every device.
    const QDateTime parsed = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!parsed.isValid() || parsed.timeSpec() == Qt::LocalTime)
        return {};
    return parsed.toUTC();
}

QString newId(int length) {
    static const QLatin1String alphabet("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_");
    QString id;
    id.reserve(length);
    for (int i = 0; i < length; ++i)
        id += QLatin1Char(alphabet[QRandomGenerator::system()->bounded(64)]);
    return id;
}

namespace {

void putDate(QJsonObject &json, const QString &key, const QDateTime &date) {
    if (date.isValid())
        json[key] = isoDate(date);
}

// Each reader answers false when the key is there with the wrong type. A
// missing key and a null both leave the default, as the other clients do.
bool readBool(const QJsonObject &json, const QString &key, bool &into) {
    const QJsonValue value = json.value(key);
    if (value.isUndefined() || value.isNull())
        return true;
    if (!value.isBool())
        return false;
    into = value.toBool();
    return true;
}

bool readString(const QJsonObject &json, const QString &key, QString &into) {
    const QJsonValue value = json.value(key);
    if (value.isUndefined() || value.isNull())
        return true;
    if (!value.isString())
        return false;
    into = value.toString();
    return true;
}

bool readOptionalString(const QJsonObject &json, const QString &key, std::optional<QString> &into) {
    QString text;
    if (!readString(json, key, text))
        return false;
    if (json.value(key).isString())
        into = text;
    return true;
}

bool readDate(const QJsonObject &json, const QString &key, QDateTime &into) {
    const QJsonValue value = json.value(key);
    if (value.isUndefined() || value.isNull())
        return true;
    if (!value.isString())
        return false;
    into = parseIsoDate(value.toString());
    return into.isValid();
}

bool readInt(const QJsonObject &json, const QString &key, std::optional<int> &into) {
    const QJsonValue value = json.value(key);
    if (value.isUndefined() || value.isNull())
        return true;
    const double number = value.toDouble();
    if (!value.isDouble() || number != static_cast<int>(number))
        return false;
    into = static_cast<int>(number);
    return true;
}

bool readStrings(const QJsonObject &json, const QString &key, QStringList &into) {
    const QJsonValue value = json.value(key);
    if (value.isUndefined() || value.isNull())
        return true;
    if (!value.isArray())
        return false;
    for (const QJsonValue &entry : value.toArray()) {
        if (!entry.isString())
            return false;
        into << entry.toString();
    }
    return true;
}

} // namespace

QJsonObject Task::toJson() const {
    QJsonObject json;
    json["id"] = id;
    json["title"] = title;
    json["description"] = description;
    json["urgent"] = urgent;
    json["important"] = important;
    json["completed"] = completed;
    putDate(json, "completedAt", completedAt);
    putDate(json, "createdAt", createdAt);
    putDate(json, "updatedAt", updatedAt);
    putDate(json, "dueDate", dueDate);
    json["recurrence"] = recurrence;
    json["tags"] = QJsonArray::fromStringList(tags);
    QJsonArray subtaskRows;
    for (const Subtask &subtask : subtasks)
        subtaskRows << QJsonObject{{"id", subtask.id}, {"title", subtask.title}, {"completed", subtask.completed}};
    json["subtasks"] = subtaskRows;
    json["dependencies"] = QJsonArray::fromStringList(dependencies);
    if (parentTaskId)
        json["parentTaskId"] = *parentTaskId;
    if (notifyBefore)
        json["notifyBefore"] = *notifyBefore;
    json["notificationEnabled"] = notificationEnabled;
    json["notificationSent"] = notificationSent;
    putDate(json, "lastNotificationAt", lastNotificationAt);
    putDate(json, "snoozedUntil", snoozedUntil);
    if (estimatedMinutes)
        json["estimatedMinutes"] = *estimatedMinutes;
    QJsonArray entryRows;
    for (const TimeEntry &entry : timeEntries) {
        QJsonObject row{{"id", entry.id}, {"startedAt", isoDate(entry.startedAt)}};
        putDate(row, "endedAt", entry.endedAt);
        if (entry.notes)
            row["notes"] = *entry.notes;
        entryRows << row;
    }
    json["timeEntries"] = entryRows;
    // The total the entries add up to, written as the web and iOS apps
    // write it. It is worked out again from the entries when read.
    if (const int spent = TimeTracking::spent(*this); spent > 0)
        json["timeSpent"] = spent;
    putDate(json, "savedAt", savedAt);
    if (focusDate)
        json["focusDate"] = *focusDate;
    if (focusRank)
        json["focusRank"] = *focusRank;
    return json;
}

std::optional<Task> Task::fromJson(const QJsonObject &json) {
    Task task;
    // Required: without these a row is not a task any client could show.
    if (!json.value("id").isString() || !json.value("title").isString() || !json.value("urgent").isBool()
        || !json.value("important").isBool() || !json.value("createdAt").isString()
        || !json.value("updatedAt").isString())
        return std::nullopt;

    bool ok = readString(json, "id", task.id) && readString(json, "title", task.title)
              && readString(json, "description", task.description) && readBool(json, "urgent", task.urgent)
              && readBool(json, "important", task.important) && readBool(json, "completed", task.completed)
              && readDate(json, "completedAt", task.completedAt) && readDate(json, "createdAt", task.createdAt)
              && readDate(json, "updatedAt", task.updatedAt) && readDate(json, "dueDate", task.dueDate)
              && readString(json, "recurrence", task.recurrence) && readStrings(json, "tags", task.tags)
              && readStrings(json, "dependencies", task.dependencies)
              && readOptionalString(json, "parentTaskId", task.parentTaskId)
              && readInt(json, "notifyBefore", task.notifyBefore)
              && readBool(json, "notificationEnabled", task.notificationEnabled)
              && readBool(json, "notificationSent", task.notificationSent)
              && readDate(json, "lastNotificationAt", task.lastNotificationAt)
              && readDate(json, "snoozedUntil", task.snoozedUntil)
              && readInt(json, "estimatedMinutes", task.estimatedMinutes) && readDate(json, "savedAt", task.savedAt)
              && readOptionalString(json, "focusDate", task.focusDate) && readInt(json, "focusRank", task.focusRank);
    static const QStringList recurrences{"none", "daily", "weekly", "monthly"};
    if (!ok || !recurrences.contains(task.recurrence))
        return std::nullopt;

    const QJsonValue subtasks = json.value("subtasks");
    if (!subtasks.isUndefined() && !subtasks.isNull()) {
        if (!subtasks.isArray())
            return std::nullopt;
        for (const QJsonValue &entry : subtasks.toArray()) {
            const QJsonObject row = entry.toObject();
            Subtask subtask;
            if (!row.value("id").isString() || !row.value("title").isString()
                || !readBool(row, "completed", subtask.completed))
                return std::nullopt;
            subtask.id = row.value("id").toString();
            subtask.title = row.value("title").toString();
            task.subtasks << subtask;
        }
    }

    const QJsonValue entries = json.value("timeEntries");
    if (!entries.isUndefined() && !entries.isNull()) {
        if (!entries.isArray())
            return std::nullopt;
        for (const QJsonValue &entry : entries.toArray()) {
            const QJsonObject row = entry.toObject();
            TimeEntry timeEntry;
            if (!row.value("id").isString() || !row.value("startedAt").isString()
                || !readDate(row, "startedAt", timeEntry.startedAt) || !readDate(row, "endedAt", timeEntry.endedAt)
                || !readOptionalString(row, "notes", timeEntry.notes))
                return std::nullopt;
            timeEntry.id = row.value("id").toString();
            task.timeEntries << timeEntry;
        }
    }
    return task;
}

QStringList TaskValidator::normalizeTags(const QStringList &raw) {
    QStringList tags;
    for (const QString &entry : raw) {
        const QString tag = entry.trimmed().toLower();
        if (!tag.isEmpty() && !tags.contains(tag))
            tags << tag;
    }
    return tags;
}

QString TaskValidator::problem(const Task &task) {
    if (task.id.size() < 4)
        return QStringLiteral("IDs must be at least 4 characters");
    if (task.title.isEmpty() || task.title.size() > 80)
        return QStringLiteral("Title must be 1 to 80 characters");
    if (task.description.size() > 600)
        return QStringLiteral("Description is limited to 600 characters");
    if (task.tags.size() > 20)
        return QStringLiteral("At most 20 tags");
    for (const QString &tag : task.tags)
        if (tag.isEmpty() || tag.size() > 30)
            return QStringLiteral("Tags must be 1 to 30 characters");
    if (task.subtasks.size() > 50)
        return QStringLiteral("At most 50 subtasks");
    for (const Subtask &subtask : task.subtasks)
        if (subtask.title.isEmpty() || subtask.title.size() > 100)
            return QStringLiteral("Subtask titles must be 1 to 100 characters");
    if (task.dependencies.size() > 50)
        return QStringLiteral("At most 50 dependencies");
    if (task.estimatedMinutes && (*task.estimatedMinutes < 1 || *task.estimatedMinutes > 10080))
        return QStringLiteral("Estimate must be 1 to 10080 minutes");
    if (task.timeEntries.size() > 1000)
        return QStringLiteral("At most 1000 time entries");
    for (const TimeEntry &entry : task.timeEntries)
        if (entry.notes && entry.notes->size() > 200)
            return QStringLiteral("Time entry notes are limited to 200 characters");
    return {};
}
