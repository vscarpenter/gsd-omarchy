#include "backup.h"

#include <algorithm>

#include <QDate>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace {

QJsonObject record(const Task &task) {
    QJsonObject row = task.toJson();
    // Backups carry the quadrant for whoever reads the file; an import
    // works it out again from the flags.
    row["quadrant"] = quadrantId(task.quadrant());
    return row;
}

QString readableId(const QJsonValue &entry) {
    const QJsonValue id = entry.toObject().value("id");
    return id.isString() ? id.toString() : QString();
}

// The pick for today's top three is read apart from the rest of the row, and
// kept only as a real date with a rank from 1 to 3: a bad pick never costs
// the task.
std::optional<Task> importedTask(const QJsonValue &entry) {
    if (!entry.isObject())
        return std::nullopt;
    QJsonObject row = entry.toObject();
    const QJsonValue date = row.take("focusDate");
    const QJsonValue rank = row.take("focusRank");
    auto task = Task::fromJson(row);
    if (!task)
        return std::nullopt;
    static const QRegularExpression dayShape(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"));
    const double number = rank.toDouble();
    if (date.isString() && dayShape.match(date.toString()).hasMatch()
        && QDate::fromString(date.toString(), Qt::ISODate).isValid() && rank.isDouble()
        && number == static_cast<int>(number) && number >= 1 && number <= 3) {
        task->focusDate = date.toString();
        task->focusRank = static_cast<int>(number);
    }
    return task;
}

QDateTime rowDate(const QJsonValue &entry, const QString &key, const QDateTime &now) {
    const QDateTime date = parseIsoDate(entry.toObject().value(key).toString());
    return date.isValid() ? date : now;
}

QSet<QString> idsOf(const StoreContents &contents) {
    QSet<QString> ids;
    for (const Task &task : contents.tasks)
        ids << task.id;
    for (const ArchivedTask &row : contents.archive)
        ids << row.task.id;
    for (const DeletedTask &row : contents.trash)
        ids << row.task.id;
    return ids;
}

} // namespace

QByteArray BackupFile::write(const Backup &backup, const QDateTime &exportedAt) {
    QJsonObject root;
    root["version"] = QStringLiteral("2.2.0");
    root["exportedAt"] = isoDate(exportedAt);
    QJsonArray tasks;
    for (const Task &task : backup.tasks)
        tasks << record(task);
    root["tasks"] = tasks;
    if (backup.archivedTasks) {
        QJsonArray rows;
        for (const ArchivedTask &archived : *backup.archivedTasks) {
            QJsonObject row = record(archived.task);
            row["archivedAt"] = isoDate(archived.archivedAt);
            rows << row;
        }
        root["archivedTasks"] = rows;
    }
    if (backup.deletedTasks) {
        QJsonArray rows;
        for (const DeletedTask &deleted : *backup.deletedTasks) {
            QJsonObject row = record(deleted.task);
            row["deletedAt"] = isoDate(deleted.deletedAt);
            rows << row;
        }
        root["deletedTasks"] = rows;
    }

    if (backup.notificationSettings)
        root["notificationSettings"] = *backup.notificationSettings;
    if (backup.archiveSettings)
        root["archiveSettings"] = *backup.archiveSettings;
    if (backup.smartViews) {
        // Oldest first, then by id, so that a cut at the limit is the same
        // cut every time.
        QList<SmartView> views = *backup.smartViews;
        std::sort(views.begin(), views.end(), [](const SmartView &a, const SmartView &b) {
            return a.createdAt != b.createdAt ? a.createdAt < b.createdAt : a.id < b.id;
        });
        QJsonArray rows;
        for (const SmartView &view : views)
            if (!view.builtIn && rows.size() < SmartViews::maxViews)
                rows << view.toJson();
        root["smartViews"] = rows;
    }
    if (backup.pinnedViews)
        root["appPreferences"] = QJsonObject{{"id", "preferences"},
                                             {"pinnedSmartViewIds", QJsonArray::fromStringList(*backup.pinnedViews)},
                                             {"maxPinnedViews", SmartViews::maxPinned},
                                             {"smartViewsEnabled", true}};

    // Qt sorts the keys and indents by four; the other exporters indent by
    // two. Line breaks inside a string are escaped, so every line's leading
    // spaces are indentation and nothing else.
    const QList<QByteArray> lines = QJsonDocument(root).toJson(QJsonDocument::Indented).split('\n');
    QByteArray out;
    for (const QByteArray &line : lines) {
        qsizetype spaces = 0;
        while (spaces < line.size() && line[spaces] == ' ')
            ++spaces;
        out += QByteArray(spaces / 2, ' ') + line.mid(spaces) + '\n';
    }
    while (out.endsWith("\n\n"))
        out.chop(1);
    return out;
}

BackupImport BackupFile::read(const QByteArray &raw, const QDateTime &now) {
    BackupImport result;
    // The size first, before any work is spent on the contents.
    if (raw.size() > maxBytes) {
        result.problem = BackupImport::Problem::TooLarge;
        return result;
    }
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    // A Replace deletes what the file does not list, so a file with no list
    // of tasks must never read as an empty one.
    if (!root.value("tasks").isArray()) {
        result.problem = BackupImport::Problem::NotABackup;
        return result;
    }
    const QJsonArray tasks = root.value("tasks").toArray();
    const QJsonValue archived = root.value("archivedTasks");
    const QJsonValue deleted = root.value("deletedTasks");
    if (tasks.size() + archived.toArray().size() + deleted.toArray().size() > maxTasks) {
        result.problem = BackupImport::Problem::TooLarge;
        return result;
    }

    const QJsonValue version = root.value("version");
    result.version = version.isString()   ? version.toString()
                     : version.isDouble() ? QString::number(version.toDouble())
                                          : QStringLiteral("1");
    // Custom smart views: one that does not read, says it is built in or
    // breaks a limit is passed over and counted, as is each past the
    // hundredth.
    if (root.value("smartViews").isArray()) {
        QList<SmartView> views;
        for (const QJsonValue &row : root.value("smartViews").toArray()) {
            const auto view = SmartViews::read(row.toObject());
            const bool twice = view && std::any_of(views.cbegin(), views.cend(),
                                                   [&](const SmartView &had) { return had.id == view->id; });
            if (view && !twice && views.size() < SmartViews::maxViews)
                views << *view;
            else
                ++result.skippedRows;
        }
        result.backup.smartViews = views;
    }
    // The pinned views: five at most, the rest cut and not refused.
    if (const QJsonValue pinned = root.value("appPreferences").toObject().value("pinnedSmartViewIds"); pinned.isArray()) {
        QStringList ids;
        for (const QJsonValue &id : pinned.toArray())
            if (id.isString() && !id.toString().isEmpty() && id.toString().size() <= 128
                && !ids.contains(id.toString()) && ids.size() < SmartViews::maxPinned)
                ids << id.toString();
        result.backup.pinnedViews = ids;
    }
    // Archiving by itself is taken when it says on or off and one of the
    // numbers of days the apps offer.
    if (const QJsonObject archiving = root.value("archiveSettings").toObject();
        archiving.value("enabled").isBool() && archiving.value("archiveAfterDays").isDouble()
        && ArchiveSettings::offers(archiving.value("archiveAfterDays").toInt()))
        result.backup.archiveSettings = archiving;
    // The reminder settings are taken when they say the two things this
    // app goes by; a record that does not is passed over, like a bad row.
    if (const QJsonObject settings = root.value("notificationSettings").toObject();
        settings.value("enabled").isBool() && settings.value("defaultReminder").isDouble()
        && settings.value("defaultReminder").toInt(-1) >= 0)
        result.backup.notificationSettings = settings;

    auto skip = [&](const QJsonValue &entry) {
        ++result.skippedRows;
        const QString id = readableId(entry);
        if (!id.isEmpty())
            result.skippedIds << id;
    };

    QSet<QString> seen;
    for (const QJsonValue &entry : tasks) {
        auto task = importedTask(entry);
        if (task)
            task->tags = TaskValidator::normalizeTags(task->tags);
        // A task over one of this app's limits is left out like any other
        // row that does not read, and costs nothing else.
        if (!task || !TaskValidator::problem(*task).isEmpty()) {
            skip(entry);
        } else if (seen.contains(task->id)) {
            ++result.skippedRows; // the same id twice: the first one stands
        } else {
            seen << task->id;
            result.backup.tasks << *task;
        }
    }
    if (archived.isArray()) {
        result.backup.archivedTasks.emplace();
        for (const QJsonValue &entry : archived.toArray()) {
            if (const auto task = importedTask(entry))
                *result.backup.archivedTasks << ArchivedTask{*task, rowDate(entry, "archivedAt", now)};
            else
                skip(entry);
        }
    }
    if (deleted.isArray()) {
        result.backup.deletedTasks.emplace();
        for (const QJsonValue &entry : deleted.toArray()) {
            if (const auto task = importedTask(entry))
                *result.backup.deletedTasks << DeletedTask{*task, rowDate(entry, "deletedAt", now)};
            else
                skip(entry);
        }
    }
    return result;
}

ImportPlan ImportPlanner::merge(const StoreContents &current, const BackupImport &file, const QDateTime &now) {
    ImportPlan plan;
    plan.contents = current;

    // Every id here is taken, wherever it sits, and so is every id the file
    // uses: a new id must not land on a task still to come.
    QSet<QString> taken = idsOf(current);
    QSet<QString> inFile;
    for (const Task &task : file.backup.tasks)
        inFile << task.id;

    // The whole map first, so a task can point at one further down the file.
    QHash<QString, QString> renamed;
    for (const Task &task : file.backup.tasks) {
        QString id = task.id;
        while (taken.contains(id) || (id != task.id && inFile.contains(id)))
            id = newId();
        renamed.insert(task.id, id);
        taken << id;
    }
    for (Task task : file.backup.tasks) {
        task.id = renamed.value(task.id);
        for (QString &dependency : task.dependencies)
            dependency = renamed.value(dependency, dependency);
        if (task.parentTaskId)
            task.parentTaskId = renamed.value(*task.parentTaskId, *task.parentTaskId);
        task.updatedAt = now;
        plan.contents.tasks << task;
        ++plan.imported;
    }

    // In the archive and the trash what is already here wins, and an id that
    // a task holds stays a task's.
    if (file.backup.archivedTasks) {
        for (const ArchivedTask &row : *file.backup.archivedTasks) {
            if (taken.contains(row.task.id) || inFile.contains(row.task.id))
                continue;
            taken << row.task.id;
            plan.contents.archive << row;
        }
    }
    if (file.backup.deletedTasks) {
        for (const DeletedTask &row : *file.backup.deletedTasks) {
            if (taken.contains(row.task.id) || inFile.contains(row.task.id))
                continue;
            taken << row.task.id;
            plan.contents.trash << row;
        }
    }
    return plan;
}

ImportPlan ImportPlanner::replace(const StoreContents &current, const BackupImport &file, const QDateTime &now) {
    ImportPlan plan;
    const QSet<QString> here = idsOf(current);
    // A task the file names in a row that did not read, and that is here:
    // this copy is kept exactly as it is, wherever it sits, and no row of
    // the file lands on it.
    auto kept = [&](const QString &id) { return file.skippedIds.contains(id) && here.contains(id); };

    int landing = file.backup.tasks.size();
    for (const ArchivedTask &row : file.backup.archivedTasks.value_or(QList<ArchivedTask>()))
        landing += file.skippedIds.contains(row.task.id) ? 0 : 1;
    for (const DeletedTask &row : file.backup.deletedTasks.value_or(QList<DeletedTask>()))
        landing += file.skippedIds.contains(row.task.id) ? 0 : 1;
    if (landing == 0 && file.skippedRows > 0) {
        plan.refused = true;
        plan.contents = current;
        return plan;
    }

    QSet<QString> used;
    for (const Task &task : current.tasks) {
        if (kept(task.id)) {
            plan.contents.tasks << task;
            used << task.id;
        } else {
            ++plan.removed;
        }
    }
    for (const ArchivedTask &row : current.archive)
        if (kept(row.task.id))
            used << row.task.id;
    for (const DeletedTask &row : current.trash)
        if (kept(row.task.id))
            used << row.task.id;

    for (Task task : file.backup.tasks) {
        if (used.contains(task.id))
            continue;
        // A task that was here and is in the file is replaced, not removed.
        for (const Task &existing : current.tasks)
            if (existing.id == task.id)
                --plan.removed;
        task.updatedAt = now;
        plan.contents.tasks << task;
        used << task.id;
        ++plan.imported;
    }

    // The archive, then the trash. A list the file has replaces the one
    // here; a list it lacks is left alone. Either way a kept row stays, and
    // an id that has landed in an earlier store is not repeated in a later one.
    QSet<QString> archived;
    for (const ArchivedTask &row : current.archive) {
        if (kept(row.task.id) || (!file.backup.archivedTasks && !used.contains(row.task.id))) {
            plan.contents.archive << row;
            archived << row.task.id;
        }
    }
    for (const ArchivedTask &row : file.backup.archivedTasks.value_or(QList<ArchivedTask>())) {
        if (used.contains(row.task.id) || archived.contains(row.task.id))
            continue;
        plan.contents.archive << row;
        archived << row.task.id;
    }
    used += archived;

    QSet<QString> trashed;
    for (const DeletedTask &row : current.trash) {
        if (kept(row.task.id) || (!file.backup.deletedTasks && !used.contains(row.task.id))) {
            plan.contents.trash << row;
            trashed << row.task.id;
        }
    }
    for (const DeletedTask &row : file.backup.deletedTasks.value_or(QList<DeletedTask>())) {
        if (used.contains(row.task.id) || trashed.contains(row.task.id))
            continue;
        plan.contents.trash << row;
        trashed << row.task.id;
    }
    return plan;
}
