#include "taskstore.h"

#include "timetracking.h"

#include <QJsonArray>

#include <algorithm>

#include "recurrence.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimeZone>
#include <QUuid>
#include <QVariant>

namespace {

QByteArray encode(const Task &task) {
    return QJsonDocument(task.toJson()).toJson(QJsonDocument::Compact);
}

std::optional<Task> decode(const QByteArray &body) {
    return Task::fromJson(QJsonDocument::fromJson(body).object());
}

} // namespace

TaskStore::TaskStore(const QString &path, Clock clock, QObject *parent)
    : QObject(parent), m_connection(QUuid::createUuid().toString()), m_clock(std::move(clock)) {
    if (path != QLatin1String(":memory:") && !QDir().mkpath(QFileInfo(path).absolutePath())) {
        fail(QStringLiteral("Could not create the folder for %1").arg(path));
        return;
    }
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connection);
    db.setDatabaseName(path);
    if (!db.open()) {
        fail(db.lastError().text());
        return;
    }
    m_open = migrate() && load();
    if (m_open) {
        loadReminderSettings();
        loadArchiveSettings();
        loadViews();
        purgeTrash();
    }
}

TaskStore::~TaskStore() {
    {
        QSqlDatabase db = QSqlDatabase::database(m_connection, false);
        if (db.isValid())
            db.close();
    }
    QSqlDatabase::removeDatabase(m_connection);
}

void TaskStore::fail(const QString &what) {
    m_error = what;
    qWarning("gsd: %s", qPrintable(what));
}

QDateTime TaskStore::currentTime() const {
    // Milliseconds, in UTC: the precision the other clients compare at.
    const QDateTime current = m_clock ? m_clock() : QDateTime::currentDateTimeUtc();
    return QDateTime::fromMSecsSinceEpoch(current.toMSecsSinceEpoch(), QTimeZone::UTC);
}

bool TaskStore::run(const QString &sql, const QVariantList &values) {
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (!query.prepare(sql)) {
        fail(query.lastError().text());
        return false;
    }
    for (const QVariant &value : values)
        query.addBindValue(value);
    if (!query.exec()) {
        fail(query.lastError().text());
        return false;
    }
    return true;
}

bool TaskStore::migrate() {
    QSqlQuery version(QSqlDatabase::database(m_connection));
    if (!version.exec(QStringLiteral("PRAGMA user_version")) || !version.next()) {
        fail(version.lastError().text());
        return false;
    }
    const int current = version.value(0).toInt();
    version.finish();
    // A file written by a newer GSD may hold what this one would misread.
    if (current > 2) {
        fail(QStringLiteral("This data was written by a newer version of GSD"));
        return false;
    }
    // Each record is the shared JSON task, whole, so a field this version
    // doesn't edit yet still survives a save.
    if (current < 1
        && !(run(QStringLiteral("CREATE TABLE tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL)"))
             && run(QStringLiteral("CREATE TABLE deleted_tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL, "
                                   "deleted_at INTEGER NOT NULL)"))
             && run(QStringLiteral("CREATE TABLE settings (key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL)"))
             && run(QStringLiteral("PRAGMA user_version = 1"))))
        return false;
    // Version 2 adds the archive, so that importing a backup keeps it.
    if (current < 2
        && !(run(QStringLiteral("CREATE TABLE archived_tasks (id TEXT PRIMARY KEY NOT NULL, body TEXT NOT NULL, "
                                "archived_at INTEGER NOT NULL)"))
             && run(QStringLiteral("PRAGMA user_version = 2"))))
        return false;
    return true;
}

bool TaskStore::reload() {
    if (!m_open || !load())
        return false;
    loadReminderSettings();
    loadArchiveSettings();
    loadViews();
    emit changed();
    return true;
}

bool TaskStore::load() {
    m_tasks.clear();
    m_trash.clear();
    m_archive.clear();
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (!query.exec(QStringLiteral("SELECT body FROM tasks"))) {
        fail(query.lastError().text());
        return false;
    }
    while (query.next()) {
        // A row that no longer reads stays in the file, untouched, rather
        // than being dropped: a later version may read it.
        if (const auto task = decode(query.value(0).toByteArray()))
            m_tasks << *task;
        else
            qWarning("gsd: skipped a task that could not be read");
    }
    if (!query.exec(QStringLiteral("SELECT body, deleted_at FROM deleted_tasks"))) {
        fail(query.lastError().text());
        return false;
    }
    while (query.next())
        if (const auto task = decode(query.value(0).toByteArray()))
            m_trash << DeletedTask{*task, QDateTime::fromMSecsSinceEpoch(query.value(1).toLongLong(), QTimeZone::UTC)};
    if (!query.exec(QStringLiteral("SELECT body, archived_at FROM archived_tasks"))) {
        fail(query.lastError().text());
        return false;
    }
    while (query.next())
        if (const auto task = decode(query.value(0).toByteArray()))
            m_archive << ArchivedTask{*task,
                                      QDateTime::fromMSecsSinceEpoch(query.value(1).toLongLong(), QTimeZone::UTC)};
    return true;
}

std::optional<Task> TaskStore::task(const QString &id) const {
    for (const Task &task : m_tasks)
        if (task.id == id)
            return task;
    return std::nullopt;
}

bool TaskStore::write(const Task &task) {
    return run(QStringLiteral("INSERT INTO tasks (id, body) VALUES (?, ?) "
                              "ON CONFLICT(id) DO UPDATE SET body = excluded.body"),
               {task.id, QString::fromUtf8(encode(task))});
}

std::optional<Task> TaskStore::add(Task task) {
    if (!m_open)
        return std::nullopt;
    if (task.id.isEmpty())
        task.id = newId();
    task.tags = TaskValidator::normalizeTags(task.tags);
    if (!task.notifyBefore)
        task.notifyBefore = m_reminders.defaultReminder;
    task.createdAt = task.updatedAt = currentTime();
    for (const Task &existing : m_tasks)
        if (existing.id == task.id)
            return std::nullopt;
    for (const DeletedTask &trashed : m_trash)
        if (trashed.task.id == task.id)
            return std::nullopt;
    for (const ArchivedTask &archived : m_archive)
        if (archived.task.id == task.id)
            return std::nullopt;
    if (!TaskValidator::problem(task).isEmpty() || !write(task))
        return std::nullopt;
    m_tasks << task;
    emit changed();
    return task;
}

std::optional<Task> TaskStore::update(Task task) {
    if (!m_open)
        return std::nullopt;
    for (Task &existing : m_tasks) {
        if (existing.id != task.id)
            continue;
        task.tags = TaskValidator::normalizeTags(task.tags);
        // Every write stores an offset: with none, another app would read
        // the task as reminding at the due time.
        if (!task.notifyBefore)
            task.notifyBefore = m_reminders.defaultReminder;
        task.createdAt = existing.createdAt;
        task.updatedAt = currentTime();
        if (!TaskValidator::problem(task).isEmpty() || !write(task))
            return std::nullopt;
        existing = task;
        emit changed();
        return task;
    }
    return std::nullopt;
}

std::optional<Task> TaskStore::setCompleted(const QString &id, bool completed, std::optional<Task> *next) {
    if (next)
        next->reset();
    auto current = task(id);
    if (!m_open || !current)
        return std::nullopt;
    if (current->completed == completed)
        return current;
    const QDateTime now = currentTime();
    current->completed = completed;
    current->completedAt = completed ? now : QDateTime();
    current->updatedAt = now;
    // The work on it is over, so its timer stops with it.
    if (completed)
        if (const auto stopped = TimeTracking::stop(*current, now))
            current = stopped;
    const std::optional<Task> following = completed ? Recurrence::next(*current, now, m_zone) : std::nullopt;

    // A state change never refuses a task for a limit it already broke
    // somewhere else: completing it must still work. The completed task and
    // the one that follows land together, or neither does.
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    if (!db.transaction()) {
        fail(db.lastError().text());
        return std::nullopt;
    }
    if (!write(*current) || (following && !write(*following)) || !db.commit()) {
        db.rollback();
        return std::nullopt;
    }
    for (Task &existing : m_tasks)
        if (existing.id == id)
            existing = *current;
    if (following)
        m_tasks << *following;
    if (next)
        *next = following;
    emit changed();
    return current;
}

std::optional<Task> TaskStore::setQuadrant(const QString &id, Quadrant quadrant) {
    auto current = task(id);
    if (!m_open || !current)
        return std::nullopt;
    if (current->quadrant() == quadrant)
        return current;
    current->urgent = quadrantUrgent(quadrant);
    current->important = quadrantImportant(quadrant);
    current->updatedAt = currentTime();
    if (!write(*current))
        return std::nullopt;
    for (Task &existing : m_tasks)
        if (existing.id == id)
            existing = *current;
    emit changed();
    return current;
}

bool TaskStore::remove(const QString &id) {
    const auto current = task(id);
    if (!m_open || !current)
        return false;
    const QDateTime deletedAt = currentTime();
    // Both halves or neither: an id is never in both places, and never lost.
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    if (!db.transaction()) {
        fail(db.lastError().text());
        return false;
    }
    // No task goes on waiting for one that is in the trash: its id leaves
    // every list of blockers first, in the same stroke.
    QList<Task> released;
    for (const Task &task : m_tasks) {
        if (!task.dependencies.contains(id))
            continue;
        Task freed = task;
        freed.dependencies.removeAll(id);
        freed.updatedAt = deletedAt;
        released << freed;
    }
    bool ok = true;
    for (const Task &freed : released)
        ok = ok && write(freed);
    if (!ok || !run(QStringLiteral("INSERT INTO deleted_tasks (id, body, deleted_at) VALUES (?, ?, ?)"),
                    {id, QString::fromUtf8(encode(*current)), deletedAt.toMSecsSinceEpoch()})
        || !run(QStringLiteral("DELETE FROM tasks WHERE id = ?"), {id}) || !db.commit()) {
        db.rollback();
        return false;
    }
    for (const Task &freed : released)
        for (Task &task : m_tasks)
            if (task.id == freed.id)
                task = freed;
    m_tasks.removeIf([&](const Task &task) { return task.id == id; });
    m_trash << DeletedTask{*current, deletedAt};
    emit changed();
    return true;
}

bool TaskStore::restore(const QString &id) {
    if (!m_open)
        return false;
    for (qsizetype i = 0; i < m_trash.size(); ++i) {
        if (m_trash[i].task.id != id)
            continue;
        const Task task = m_trash[i].task;
        QSqlDatabase db = QSqlDatabase::database(m_connection);
        if (!db.transaction()) {
            fail(db.lastError().text());
            return false;
        }
        if (!write(task) || !run(QStringLiteral("DELETE FROM deleted_tasks WHERE id = ?"), {id}) || !db.commit()) {
            db.rollback();
            return false;
        }
        m_trash.removeAt(i);
        m_tasks << task;
        emit changed();
        return true;
    }
    return false;
}

int TaskStore::purgeTrash() {
    if (!m_open)
        return 0;
    // The start of the local day 30 days back, as iOS and Android count it.
    // A record deleted exactly then is kept.
    const QDateTime cutoff = today().addDays(-30).startOfDay(m_zone);
    const qint64 before = cutoff.toMSecsSinceEpoch();
    if (!run(QStringLiteral("DELETE FROM deleted_tasks WHERE deleted_at < ?"), {before}))
        return 0;
    const qsizetype had = m_trash.size();
    m_trash.removeIf([&](const DeletedTask &trashed) { return trashed.deletedAt.toMSecsSinceEpoch() < before; });
    if (had != m_trash.size())
        emit changed();
    return static_cast<int>(had - m_trash.size());
}

QStringList TaskStore::archive(const QStringList &ids) {
    if (!m_open)
        return {};
    const QDateTime archivedAt = currentTime();
    QList<Task> going;
    for (const QString &id : ids)
        if (const auto current = task(id); current && current->completed)
            going << *current;
    if (going.isEmpty())
        return {};
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    if (!db.transaction()) {
        fail(db.lastError().text());
        return {};
    }
    bool ok = true;
    for (const Task &task : going)
        ok = ok && run(QStringLiteral("INSERT INTO archived_tasks (id, body, archived_at) VALUES (?, ?, ?)"),
                       {task.id, QString::fromUtf8(encode(task)), archivedAt.toMSecsSinceEpoch()})
             && run(QStringLiteral("DELETE FROM tasks WHERE id = ?"), {task.id});
    if (!ok || !db.commit()) {
        db.rollback();
        return {};
    }
    QStringList gone;
    for (const Task &task : going) {
        m_tasks.removeIf([&](const Task &existing) { return existing.id == task.id; });
        m_archive << ArchivedTask{task, archivedAt};
        gone << task.id;
    }
    emit changed();
    return gone;
}

void TaskStore::loadViews() {
    m_views.clear();
    for (const QJsonValue &row : QJsonDocument::fromJson(setting(QStringLiteral("smartViews")).toUtf8()).array())
        if (const auto view = SmartViews::read(row.toObject()); view && m_views.size() < SmartViews::maxViews)
            m_views << *view;
    m_pinned.clear();
    const QJsonObject preferences = QJsonDocument::fromJson(setting(QStringLiteral("appPreferences")).toUtf8()).object();
    for (const QJsonValue &id : preferences.value(QStringLiteral("pinnedSmartViewIds")).toArray())
        if (id.isString() && !m_pinned.contains(id.toString()) && m_pinned.size() < SmartViews::maxPinned)
            m_pinned << id.toString();
}

void TaskStore::storeViews() {
    QJsonArray rows;
    for (const SmartView &view : m_views)
        rows << view.toJson();
    setSetting(QStringLiteral("smartViews"), QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact)));
    // The preferences as the other apps keep them, with theirs left as
    // they came.
    QJsonObject preferences = QJsonDocument::fromJson(setting(QStringLiteral("appPreferences")).toUtf8()).object();
    preferences[QStringLiteral("id")] = QStringLiteral("preferences");
    preferences[QStringLiteral("pinnedSmartViewIds")] = QJsonArray::fromStringList(m_pinned);
    setSetting(QStringLiteral("appPreferences"),
               QString::fromUtf8(QJsonDocument(preferences).toJson(QJsonDocument::Compact)));
}

bool TaskStore::putView(const SmartView &view) {
    if (!m_open || view.builtIn || !SmartViews::read(view.toJson()))
        return false;
    bool known = false;
    for (SmartView &existing : m_views)
        if (existing.id == view.id) {
            existing = view;
            known = true;
        }
    if (!known) {
        if (m_views.size() >= SmartViews::maxViews)
            return false;
        m_views << view;
    }
    storeViews();
    emit changed();
    return true;
}

bool TaskStore::removeView(const QString &id) {
    if (!m_open || m_views.removeIf([&](const SmartView &view) { return view.id == id; }) == 0)
        return false;
    m_pinned.removeAll(id);
    storeViews();
    emit changed();
    return true;
}

void TaskStore::setPinnedViews(const QStringList &ids) {
    QStringList pinned;
    for (const QString &id : ids)
        if (!id.isEmpty() && !pinned.contains(id) && pinned.size() < SmartViews::maxPinned)
            pinned << id;
    if (!m_open || pinned == m_pinned)
        return;
    m_pinned = pinned;
    storeViews();
    emit changed();
}

void TaskStore::loadArchiveSettings() {
    const QJsonObject stored = QJsonDocument::fromJson(setting(QStringLiteral("archiveSettings")).toUtf8()).object();
    m_archiving = {};
    m_archiving.enabled = stored.value(QStringLiteral("enabled")).toBool(false);
    if (const int days = stored.value(QStringLiteral("archiveAfterDays")).toInt(); ArchiveSettings::offers(days))
        m_archiving.afterDays = days;
}

void TaskStore::setArchiveSettings(const ArchiveSettings &settings) {
    if (!ArchiveSettings::offers(settings.afterDays))
        return;
    // Kept as the record a backup carries.
    const QJsonObject stored{{QStringLiteral("id"), QStringLiteral("settings")},
                             {QStringLiteral("enabled"), settings.enabled},
                             {QStringLiteral("archiveAfterDays"), settings.afterDays}};
    setSetting(QStringLiteral("archiveSettings"), QString::fromUtf8(QJsonDocument(stored).toJson(QJsonDocument::Compact)));
    loadArchiveSettings();
}

QStringList TaskStore::dueForArchive() const {
    if (!m_archiving.enabled)
        return {};
    // Days as the calendar counts them here, so a changed clock in between
    // does not move the hour a task goes.
    const QDateTime cutoff = currentTime().toTimeZone(timeZone()).addDays(-m_archiving.afterDays);
    QStringList due;
    for (const Task &task : m_tasks)
        if (task.completed && task.completedAt.isValid() && !task.savedAt.isValid() && task.completedAt < cutoff)
            due << task.id;
    return due;
}

bool TaskStore::unarchive(const QString &id) {
    if (!m_open)
        return false;
    for (qsizetype i = 0; i < m_archive.size(); ++i) {
        if (m_archive[i].task.id != id)
            continue;
        const Task task = m_archive[i].task;
        QSqlDatabase db = QSqlDatabase::database(m_connection);
        if (!db.transaction()) {
            fail(db.lastError().text());
            return false;
        }
        if (!write(task) || !run(QStringLiteral("DELETE FROM archived_tasks WHERE id = ?"), {id}) || !db.commit()) {
            db.rollback();
            return false;
        }
        m_archive.removeAt(i);
        m_tasks << task;
        emit changed();
        return true;
    }
    return false;
}

bool TaskStore::deleteArchived(const QString &id) {
    const bool there = std::any_of(m_archive.cbegin(), m_archive.cend(),
                                   [&](const ArchivedTask &archived) { return archived.task.id == id; });
    if (!m_open || !there || !run(QStringLiteral("DELETE FROM archived_tasks WHERE id = ?"), {id}))
        return false;
    m_archive.removeIf([&](const ArchivedTask &archived) { return archived.task.id == id; });
    emit changed();
    return true;
}

bool TaskStore::deleteTrashed(const QString &id) {
    const bool there = std::any_of(m_trash.cbegin(), m_trash.cend(),
                                   [&](const DeletedTask &trashed) { return trashed.task.id == id; });
    if (!m_open || !there || !run(QStringLiteral("DELETE FROM deleted_tasks WHERE id = ?"), {id}))
        return false;
    m_trash.removeIf([&](const DeletedTask &trashed) { return trashed.task.id == id; });
    emit changed();
    return true;
}

int TaskStore::emptyTrash() {
    if (!m_open || m_trash.isEmpty() || !run(QStringLiteral("DELETE FROM deleted_tasks")))
        return 0;
    const int emptied = static_cast<int>(m_trash.size());
    m_trash.clear();
    emit changed();
    return emptied;
}

Backup TaskStore::backup() const {
    Backup backup;
    backup.tasks = m_tasks;
    if (!m_archive.isEmpty())
        backup.archivedTasks = m_archive;
    backup.deletedTasks = m_trash;
    // The record as it is kept, with what the other apps expect of one
    // filled in where this app has never written it.
    QJsonObject settings = QJsonDocument::fromJson(setting(QStringLiteral("notificationSettings")).toUtf8()).object();
    settings[QStringLiteral("id")] = QStringLiteral("settings");
    settings[QStringLiteral("enabled")] = m_reminders.enabled;
    settings[QStringLiteral("defaultReminder")] = m_reminders.defaultReminder;
    if (!settings.value(QStringLiteral("soundEnabled")).isBool())
        settings[QStringLiteral("soundEnabled")] = true;
    if (!settings.value(QStringLiteral("permissionAsked")).isBool())
        settings[QStringLiteral("permissionAsked")] = false;
    if (!settings.value(QStringLiteral("updatedAt")).isString())
        settings[QStringLiteral("updatedAt")] = isoDate(currentTime());
    if (!m_reminders.quietStart.isValid()) {
        settings.remove(QStringLiteral("quietHoursStart"));
        settings.remove(QStringLiteral("quietHoursEnd"));
    }
    backup.notificationSettings = settings;
    backup.archiveSettings = QJsonObject{{QStringLiteral("id"), QStringLiteral("settings")},
                                         {QStringLiteral("enabled"), m_archiving.enabled},
                                         {QStringLiteral("archiveAfterDays"), m_archiving.afterDays}};
    backup.smartViews = m_views;
    backup.pinnedViews = m_pinned;
    return backup;
}

ImportPlan TaskStore::importBackup(const BackupImport &file, bool replace, bool *applied) {
    if (applied)
        *applied = false;
    const QDateTime stamp = currentTime();
    const ImportPlan plan = replace ? ImportPlanner::replace(contents(), file, stamp)
                                    : ImportPlanner::merge(contents(), file, stamp);
    if (!m_open || plan.refused || file.problem != BackupImport::Problem::None)
        return plan;
    const bool written = replaceContents(plan.contents);
    if (applied)
        *applied = written;
    // A Replace makes this app match the file, how it reminds included.
    // A Merge only adds tasks, and leaves this device's settings be.
    // Views are no setting of the device: a Merge takes the file's too,
    // each by its id, and a Replace has what the file has, none included.
    // Which are pinned is a setting, so only a Replace takes that.
    if (written && file.backup.smartViews) {
        if (replace)
            m_views.clear();
        for (const SmartView &view : *file.backup.smartViews) {
            const auto known = std::find_if(m_views.begin(), m_views.end(),
                                            [&](const SmartView &had) { return had.id == view.id; });
            if (known != m_views.end())
                *known = view;
            else if (m_views.size() < SmartViews::maxViews)
                m_views << view;
        }
        if (replace && file.backup.pinnedViews)
            m_pinned = *file.backup.pinnedViews;
        // A view that is gone is no longer pinned.
        m_pinned.removeIf([&](const QString &id) {
            const QList<SmartView> builtIns = SmartViews::builtIns();
            auto has = [&](const QList<SmartView> &views) {
                return std::any_of(views.cbegin(), views.cend(), [&](const SmartView &view) { return view.id == id; });
            };
            return !has(m_views) && !has(builtIns);
        });
        storeViews();
    } else if (written && replace && file.backup.pinnedViews) {
        m_pinned = *file.backup.pinnedViews;
        storeViews();
    }
    if (written && replace && (file.backup.notificationSettings || file.backup.archiveSettings)) {
        if (file.backup.notificationSettings)
            setSetting(QStringLiteral("notificationSettings"),
                       QString::fromUtf8(QJsonDocument(*file.backup.notificationSettings).toJson(QJsonDocument::Compact)));
        if (file.backup.archiveSettings)
            setSetting(QStringLiteral("archiveSettings"),
                       QString::fromUtf8(QJsonDocument(*file.backup.archiveSettings).toJson(QJsonDocument::Compact)));
        loadReminderSettings();
        loadArchiveSettings();
    }
    // Said once, when all that the file brought is in.
    if (written)
        emit changed();
    return plan;
}

bool TaskStore::replaceContents(const StoreContents &next) {
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    if (!db.transaction()) {
        fail(db.lastError().text());
        return false;
    }
    // Only the rows that go are deleted, by id, and the rest are written
    // over: a row this version could not read is not ours to drop.
    auto drop = [&](const QString &table, const QSet<QString> &before, const QSet<QString> &after) {
        for (const QString &id : before)
            if (!after.contains(id) && !run(QStringLiteral("DELETE FROM %1 WHERE id = ?").arg(table), {id}))
                return false;
        return true;
    };
    QSet<QString> tasksBefore, tasksAfter, archiveBefore, archiveAfter, trashBefore, trashAfter;
    for (const Task &task : m_tasks)
        tasksBefore << task.id;
    for (const Task &task : next.tasks)
        tasksAfter << task.id;
    for (const ArchivedTask &row : m_archive)
        archiveBefore << row.task.id;
    for (const ArchivedTask &row : next.archive)
        archiveAfter << row.task.id;
    for (const DeletedTask &row : m_trash)
        trashBefore << row.task.id;
    for (const DeletedTask &row : next.trash)
        trashAfter << row.task.id;

    bool ok = drop(QStringLiteral("tasks"), tasksBefore, tasksAfter)
              && drop(QStringLiteral("archived_tasks"), archiveBefore, archiveAfter)
              && drop(QStringLiteral("deleted_tasks"), trashBefore, trashAfter);
    for (qsizetype i = 0; ok && i < next.tasks.size(); ++i)
        ok = write(next.tasks[i]);
    for (qsizetype i = 0; ok && i < next.archive.size(); ++i)
        ok = run(QStringLiteral("INSERT INTO archived_tasks (id, body, archived_at) VALUES (?, ?, ?) "
                                "ON CONFLICT(id) DO UPDATE SET body = excluded.body, archived_at = excluded.archived_at"),
                 {next.archive[i].task.id, QString::fromUtf8(encode(next.archive[i].task)),
                  next.archive[i].archivedAt.toMSecsSinceEpoch()});
    for (qsizetype i = 0; ok && i < next.trash.size(); ++i)
        ok = run(QStringLiteral("INSERT INTO deleted_tasks (id, body, deleted_at) VALUES (?, ?, ?) "
                                "ON CONFLICT(id) DO UPDATE SET body = excluded.body, deleted_at = excluded.deleted_at"),
                 {next.trash[i].task.id, QString::fromUtf8(encode(next.trash[i].task)),
                  next.trash[i].deletedAt.toMSecsSinceEpoch()});
    if (!ok || !db.commit()) {
        db.rollback();
        return false;
    }
    m_tasks = next.tasks;
    m_archive = next.archive;
    m_trash = next.trash;
    return true;
}

void TaskStore::loadReminderSettings() {
    const QJsonObject stored = QJsonDocument::fromJson(setting(QStringLiteral("notificationSettings")).toUtf8()).object();
    m_reminders = {};
    m_reminders.enabled = stored.value(QStringLiteral("enabled")).toBool(true);
    const int minutes = stored.value(QStringLiteral("defaultReminder")).toInt(15);
    m_reminders.defaultReminder = minutes >= 0 ? minutes : 15;
    m_reminders.setQuietHours(stored.value(QStringLiteral("quietHoursStart")).toString(),
                              stored.value(QStringLiteral("quietHoursEnd")).toString());
}

void TaskStore::setReminderSettings(const ReminderSettings &settings) {
    // Kept as the record a backup carries. What it holds besides, such as
    // another app's switch for sound, stays as it came.
    QJsonObject stored = QJsonDocument::fromJson(setting(QStringLiteral("notificationSettings")).toUtf8()).object();
    stored[QStringLiteral("enabled")] = settings.enabled;
    stored[QStringLiteral("defaultReminder")] = settings.defaultReminder;
    stored.remove(QStringLiteral("quietHoursStart"));
    stored.remove(QStringLiteral("quietHoursEnd"));
    if (settings.quietStart.isValid() && settings.quietEnd.isValid()) {
        stored[QStringLiteral("quietHoursStart")] = settings.quietStart.toString(QStringLiteral("HH:mm"));
        stored[QStringLiteral("quietHoursEnd")] = settings.quietEnd.toString(QStringLiteral("HH:mm"));
    }
    stored[QStringLiteral("updatedAt")] = isoDate(currentTime());
    setSetting(QStringLiteral("notificationSettings"), QString::fromUtf8(QJsonDocument(stored).toJson(QJsonDocument::Compact)));
    loadReminderSettings();
    emit changed();
}

bool TaskStore::markReminderSent(const QString &id) {
    if (!m_open)
        return false;
    for (Task &existing : m_tasks) {
        if (existing.id != id)
            continue;
        Task sent = existing;
        sent.notificationSent = true;
        sent.lastNotificationAt = currentTime();
        if (!write(sent))
            return false;
        existing = sent;
        emit changed();
        return true;
    }
    return false;
}

std::optional<Task> TaskStore::snooze(const QString &id, const QDateTime &until) {
    auto current = task(id);
    if (!current)
        return std::nullopt;
    const QDateTime longest = currentTime().addDays(Snooze::maxDays);
    current->snoozedUntil = until.isValid() ? std::min(until.toUTC(), longest) : QDateTime();
    return update(*current);
}

std::optional<Task> TaskStore::startTimer(const QString &id) {
    const auto current = task(id);
    if (!current || current->completed || current->savedAt.isValid())
        return std::nullopt;
    const auto started = TimeTracking::start(*current, currentTime());
    return started ? update(*started) : std::nullopt;
}

std::optional<Task> TaskStore::stopTimer(const QString &id) {
    const auto current = task(id);
    if (!m_open || !current)
        return std::nullopt;
    auto stopped = TimeTracking::stop(*current, currentTime());
    if (!stopped)
        return std::nullopt;
    // A state change: it must work for a task over a limit somewhere too,
    // or its timer could never be stopped.
    stopped->updatedAt = currentTime();
    if (!write(*stopped))
        return std::nullopt;
    for (Task &existing : m_tasks)
        if (existing.id == id)
            existing = *stopped;
    emit changed();
    return stopped;
}

QString TaskStore::setting(const QString &key, const QString &fallback) const {
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare(QStringLiteral("SELECT value FROM settings WHERE key = ?"));
    query.addBindValue(key);
    return m_open && query.exec() && query.next() ? query.value(0).toString() : fallback;
}

void TaskStore::setSetting(const QString &key, const QString &value) {
    if (m_open)
        run(QStringLiteral("INSERT INTO settings (key, value) VALUES (?, ?) "
                           "ON CONFLICT(key) DO UPDATE SET value = excluded.value"),
            {key, value});
}
