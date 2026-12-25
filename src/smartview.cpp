#include "smartview.h"

#include "dependencies.h"

#include <QJsonArray>
#include <algorithm>

namespace {

QStringList strings(const QJsonValue &value) {
    QStringList list;
    for (const QJsonValue &entry : value.toArray())
        if (entry.isString())
            list << entry.toString();
    return list;
}

} // namespace

bool FilterCriteria::matches(const Task &task, const QList<Task> &allTasks, const QDateTime &now,
                             const QTimeZone &zone) const {
    if (task.savedAt.isValid())
        return false;
    if (!quadrants.isEmpty() && !quadrants.contains(quadrantId(task.quadrant())))
        return false;
    if ((status == Status::Active && task.completed) || (status == Status::Completed && !task.completed))
        return false;
    for (const QString &tag : tags)
        if (!task.tags.contains(tag))
            return false;
    if (dueFrom.isValid() || dueUntil.isValid()) {
        if (!task.dueDate.isValid() || (dueFrom.isValid() && task.dueDate < dueFrom)
            || (dueUntil.isValid() && task.dueDate > dueUntil))
            return false;
    }
    const QDate today = now.toTimeZone(zone).date();
    const QDate dueDay = task.dueDate.isValid() ? task.dueDate.toTimeZone(zone).date() : QDate();
    const bool open = dueDay.isValid() && !task.completed;
    if (overdue && !(open && dueDay < today))
        return false;
    if (dueToday && !(open && dueDay == today))
        return false;
    if (dueThisWeek && !(open && dueDay >= today && dueDay < today.addDays(7)))
        return false;
    if (noDueDate && task.dueDate.isValid())
        return false;
    if (!recurrence.isEmpty() && !recurrence.contains(task.recurrence))
        return false;
    const QDateTime sevenDaysAgo = now.addSecs(-7 * 86400);
    if (recentlyAdded && task.createdAt < sevenDaysAgo)
        return false;
    if (recentlyCompleted && !(task.completed && task.completedAt.isValid() && task.completedAt >= sevenDaysAgo))
        return false;
    if (readyToWork && (task.completed || !DependencyGraph::uncompletedBlockers(allTasks, task).isEmpty()))
        return false;
    // One run of text, trimmed, with no folding of accents; only spaces is
    // the same as nothing typed.
    const QString query = searchQuery.trimmed().toLower();
    if (!query.isEmpty()) {
        bool found = task.title.toLower().contains(query) || task.description.toLower().contains(query);
        for (const QString &tag : task.tags)
            found = found || tag.toLower().contains(query);
        for (const Subtask &subtask : task.subtasks)
            found = found || subtask.title.toLower().contains(query);
        if (!found)
            return false;
    }
    return true;
}

FilterCriteria FilterCriteria::fromJson(const QJsonObject &json) {
    FilterCriteria criteria;
    criteria.quadrants = strings(json.value("quadrants"));
    const QString status = json.value("status").toString();
    criteria.status = status == QLatin1String("active")      ? Status::Active
                      : status == QLatin1String("completed") ? Status::Completed
                                                             : Status::All;
    criteria.tags = strings(json.value("tags"));
    const QJsonObject range = json.value("dueDateRange").toObject();
    criteria.dueFrom = parseIsoDate(range.value("start").toString());
    criteria.dueUntil = parseIsoDate(range.value("end").toString());
    criteria.overdue = json.value("overdue").toBool();
    criteria.dueToday = json.value("dueToday").toBool();
    criteria.dueThisWeek = json.value("dueThisWeek").toBool();
    criteria.noDueDate = json.value("noDueDate").toBool();
    criteria.recurrence = strings(json.value("recurrence"));
    criteria.recentlyAdded = json.value("recentlyAdded").toBool();
    criteria.recentlyCompleted = json.value("recentlyCompleted").toBool();
    criteria.readyToWork = json.value("readyToWork").toBool();
    criteria.searchQuery = json.value("searchQuery").toString();
    return criteria;
}

QJsonObject FilterCriteria::toJson() const {
    QJsonObject json;
    json["status"] = status == Status::Active      ? QStringLiteral("active")
                     : status == Status::Completed ? QStringLiteral("completed")
                                                   : QStringLiteral("all");
    if (!quadrants.isEmpty())
        json["quadrants"] = QJsonArray::fromStringList(quadrants);
    if (!tags.isEmpty())
        json["tags"] = QJsonArray::fromStringList(tags);
    if (dueFrom.isValid() || dueUntil.isValid()) {
        QJsonObject range;
        if (dueFrom.isValid())
            range["start"] = isoDate(dueFrom);
        if (dueUntil.isValid())
            range["end"] = isoDate(dueUntil);
        json["dueDateRange"] = range;
    }
    if (overdue)
        json["overdue"] = true;
    if (dueToday)
        json["dueToday"] = true;
    if (dueThisWeek)
        json["dueThisWeek"] = true;
    if (noDueDate)
        json["noDueDate"] = true;
    if (!recurrence.isEmpty())
        json["recurrence"] = QJsonArray::fromStringList(recurrence);
    if (recentlyAdded)
        json["recentlyAdded"] = true;
    if (recentlyCompleted)
        json["recentlyCompleted"] = true;
    if (readyToWork)
        json["readyToWork"] = true;
    if (!searchQuery.trimmed().isEmpty())
        json["searchQuery"] = searchQuery;
    return json;
}

QJsonObject SmartView::toJson() const {
    QJsonObject json = rest;
    json["id"] = id;
    json["name"] = name;
    json["icon"] = icon;
    json["criteria"] = criteria.toJson();
    json["isBuiltIn"] = builtIn;
    json["createdAt"] = isoDate(createdAt);
    json["updatedAt"] = isoDate(updatedAt);
    return json;
}

namespace SmartViews {

QList<SmartView> builtIns() {
    using Status = FilterCriteria::Status;
    auto view = [](const char *id, const char *name, const char *icon, const FilterCriteria &criteria) {
        SmartView made;
        made.id = QString::fromLatin1(id);
        made.name = QString::fromLatin1(name);
        made.icon = QString::fromLatin1(icon);
        made.criteria = criteria;
        made.builtIn = true;
        made.createdAt = made.updatedAt = QDateTime::fromMSecsSinceEpoch(0, QTimeZone::UTC);
        return made;
    };
    auto with = [](Status status, auto set) {
        FilterCriteria criteria;
        criteria.status = status;
        set(criteria);
        return criteria;
    };
    return {
        view("today-focus", "Today's Focus", "adjust",
             with(Status::Active, [](FilterCriteria &c) { c.quadrants = {QStringLiteral("urgent-important")}; })),
        view("this-week", "This Week", "calendar_month", with(Status::Active, [](FilterCriteria &c) { c.dueThisWeek = true; })),
        view("overdue", "Overdue Backlog", "warning", with(Status::Active, [](FilterCriteria &c) { c.overdue = true; })),
        view("no-deadline", "No Deadline", "event_busy", with(Status::Active, [](FilterCriteria &c) { c.noDueDate = true; })),
        view("recently-added", "Recently Added", "auto_awesome",
             with(Status::Active, [](FilterCriteria &c) { c.recentlyAdded = true; })),
        view("weeks-wins", "This Week's Wins", "verified",
             with(Status::Completed, [](FilterCriteria &c) { c.recentlyCompleted = true; })),
        view("all-completed", "All Completed", "check_circle", with(Status::Completed, [](FilterCriteria &) {})),
        view("recurring", "Recurring Tasks", "repeat", with(Status::Active, [](FilterCriteria &c) {
                 c.recurrence = {QStringLiteral("daily"), QStringLiteral("weekly"), QStringLiteral("monthly")};
             })),
        view("ready-to-work", "Ready to Work", "bolt", with(Status::Active, [](FilterCriteria &c) { c.readyToWork = true; })),
    };
}

std::optional<SmartView> read(const QJsonObject &json) {
    if (json.value("isBuiltIn").toBool() || !json.value("id").isString() || !json.value("name").isString()
        || !json.value("criteria").isObject())
        return std::nullopt;
    SmartView view;
    view.id = json.value("id").toString();
    view.name = json.value("name").toString();
    view.icon = json.value("icon").toString();
    const QJsonObject criteria = json.value("criteria").toObject();
    view.criteria = FilterCriteria::fromJson(criteria);
    // The limits a backup's view must keep to.
    if (view.id.isEmpty() || view.id.size() > 128 || view.name.isEmpty() || view.name.size() > 80
        || view.icon.size() > 64 || view.criteria.searchQuery.size() > 600
        || criteria.value("tags").toArray().size() > 200 || criteria.value("quadrants").toArray().size() > 4
        || criteria.value("recurrence").toArray().size() > 4)
        return std::nullopt;
    for (const QString &tag : view.criteria.tags)
        if (tag.isEmpty() || tag.size() > 30)
            return std::nullopt;
    for (const SmartView &builtIn : builtIns())
        if (builtIn.id == view.id)
            return std::nullopt;
    view.createdAt = parseIsoDate(json.value("createdAt").toString());
    view.updatedAt = parseIsoDate(json.value("updatedAt").toString());
    if (!view.createdAt.isValid())
        view.createdAt = QDateTime::fromMSecsSinceEpoch(0, QTimeZone::UTC);
    if (!view.updatedAt.isValid())
        view.updatedAt = view.createdAt;
    view.rest = json;
    for (const char *known : {"id", "name", "icon", "criteria", "isBuiltIn", "createdAt", "updatedAt"})
        view.rest.remove(QLatin1String(known));
    return view;
}

QList<Task> list(const FilterCriteria &criteria, const QList<Task> &allTasks, const QDateTime &now,
                 const QTimeZone &zone) {
    QList<Task> found;
    for (const Task &task : allTasks)
        if (criteria.matches(task, allTasks, now, zone))
            found << task;
    if (criteria.status == FilterCriteria::Status::Completed) {
        std::stable_sort(found.begin(), found.end(), [](const Task &a, const Task &b) {
            if (a.completedAt.isValid() != b.completedAt.isValid())
                return a.completedAt.isValid();
            if (a.completedAt != b.completedAt)
                return a.completedAt > b.completedAt;
            return a.createdAt > b.createdAt;
        });
    } else {
        std::stable_sort(found.begin(), found.end(), [](const Task &a, const Task &b) {
            if (a.dueDate.isValid() != b.dueDate.isValid())
                return a.dueDate.isValid();
            if (a.dueDate != b.dueDate)
                return a.dueDate < b.dueDate;
            return a.createdAt > b.createdAt;
        });
    }
    return found;
}

} // namespace SmartViews
