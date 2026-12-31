#include "taskstore.h"

#include "escalation.h"
#include <QHash>
#include "timetracking.h"
#include "topthree.h"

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
    if (current > 3) {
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
    // Version 3 adds what the sync keeps: the changes that wait to be
    // sent, and what each run did. The tasks already here each get a place
    // in the queue, as they are, so that a first sign-in uploads them.
    if (current < 3
        && !(run(QStringLiteral("CREATE TABLE sync_queue (id INTEGER PRIMARY KEY AUTOINCREMENT, task_id TEXT NOT NULL, "
                                "operation TEXT NOT NULL, timestamp INTEGER NOT NULL, "
                                "retry_count INTEGER NOT NULL DEFAULT 0, payload TEXT, "
                                "status TEXT NOT NULL DEFAULT 'pending', last_error TEXT, last_attempt_at INTEGER, "
                                "failed_at INTEGER)"))
             && run(QStringLiteral("CREATE TABLE sync_history (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                                   "timestamp INTEGER NOT NULL, body TEXT NOT NULL)"))
             && run(QStringLiteral("INSERT INTO sync_queue (task_id, operation, timestamp, payload) "
                                   "SELECT id, 'update', ?, body FROM tasks"),
                    {QDateTime::currentMSecsSinceEpoch()})
             && run(QStringLiteral("PRAGMA user_version = 3"))))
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

bool TaskStore::catchUp() {
    const auto version = dataVersion();
    if (!m_open || !version)
        return false;
    if (*version == m_dataVersion)
        return true;
    QHash<QString, QByteArray> before;
    for (const Task &task : m_tasks)
        before.insert(task.id, encode(task));
    if (!load())
        return false;
    loadReminderSettings();
    loadArchiveSettings();
    loadViews();
    QStringList touched;
    for (const Task &task : m_tasks)
        if (before.take(task.id) != encode(task))
            touched << task.id;
    // What is left in there is no longer among the tasks.
    announceRemote(touched + before.keys());
    return true;
}

void TaskStore::watchFile() {
    const QString path = QSqlDatabase::database(m_connection).databaseName();
    if (!m_open || path == QLatin1String(":memory:"))
        return;
    // One write touches the file several times.
    m_settle.setSingleShot(true);
    m_settle.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_settle.start(); });
    connect(&m_settle, &QTimer::timeout, this, &TaskStore::catchUp);
    m_watcher.addPath(path);
}

std::optional<qint64> TaskStore::dataVersion() const {
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (!query.exec(QStringLiteral("PRAGMA data_version")) || !query.next())
        return std::nullopt;
    return query.value(0).toLongLong();
}

bool TaskStore::load() {
    // Taken first: a write that lands while the tables are read is then
    // caught up with next time.
    const auto version = dataVersion();
    if (!version) {
        fail(QStringLiteral("Could not read the data file"));
        return false;
    }
    // Kept aside until all of it is read, so a read that fails does not
    // leave the store looking empty.
    QList<Task> tasks;
    QList<DeletedTask> trash;
    QList<ArchivedTask> archive;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (!query.exec(QStringLiteral("SELECT body FROM tasks"))) {
        fail(query.lastError().text());
        return false;
    }
    while (query.next()) {
        // A row that no longer reads stays in the file, untouched, rather
        // than being dropped: a later version may read it.
        if (const auto task = decode(query.value(0).toByteArray()))
            tasks << *task;
        else
            qWarning("gsd: skipped a task that could not be read");
    }
    if (!query.exec(QStringLiteral("SELECT body, deleted_at FROM deleted_tasks"))) {
        fail(query.lastError().text());
        return false;
    }
    while (query.next())
        if (const auto task = decode(query.value(0).toByteArray()))
            trash << DeletedTask{*task, QDateTime::fromMSecsSinceEpoch(query.value(1).toLongLong(), QTimeZone::UTC)};
    if (!query.exec(QStringLiteral("SELECT body, archived_at FROM archived_tasks"))) {
        fail(query.lastError().text());
        return false;
    }
    while (query.next())
        if (const auto task = decode(query.value(0).toByteArray()))
            archive << ArchivedTask{*task, QDateTime::fromMSecsSinceEpoch(query.value(1).toLongLong(), QTimeZone::UTC)};
    m_tasks = tasks;
    m_trash = trash;
    m_archive = archive;
    m_dataVersion = *version;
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
    if (!TaskValidator::problem(task).isEmpty() || !save(task, QueueItem::Op::Create))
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
        if (!TaskValidator::problem(task).isEmpty() || !save(task, QueueItem::Op::Update))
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
    if (!m_open || !current || (current->savedAt.isValid() && completed))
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
    m_inTransaction = true;
    const bool landed = save(*current, QueueItem::Op::Update) && (!following || save(*following, QueueItem::Op::Create));
    m_inTransaction = false;
    if (!landed || !db.commit()) {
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
    if (!save(*current, QueueItem::Op::Update))
        return std::nullopt;
    for (Task &existing : m_tasks)
        if (existing.id == id)
            existing = *current;
    emit changed();
    return current;
}

std::optional<Task> TaskStore::moveToSaved(const QString &id) {
    auto current = task(id);
    if (!m_open || !current || !SavedPlacement::canSave(*current))
        return std::nullopt;
    if (current->savedAt.isValid())
        return current;
    const QDateTime now = currentTime();
    current->savedAt = now;
    current->updatedAt = now;
    if (!current->notifyBefore)
        current->notifyBefore = m_reminders.defaultReminder;
    if (!save(*current, QueueItem::Op::Update))
        return std::nullopt;
    for (Task &existing : m_tasks)
        if (existing.id == id)
            existing = *current;
    emit changed();
    return current;
}

std::optional<Task> TaskStore::updateSavedNotes(const QString &id, const QString &notes) {
    auto current = task(id);
    if (!m_open || !current || !current->savedAt.isValid() || notes.size() > 600)
        return std::nullopt;
    current->description = notes;
    return update(*current);
}

std::optional<Task> TaskStore::returnToMatrix(const QString &id, Quadrant quadrant, const QDateTime &dueDate) {
    auto current = task(id);
    if (!m_open || !current || !current->savedAt.isValid())
        return std::nullopt;
    current->savedAt = {};
    current->urgent = quadrantUrgent(quadrant);
    current->important = quadrantImportant(quadrant);
    current->dueDate = dueDate;
    current->notificationSent = false;
    current->lastNotificationAt = {};
    current->snoozedUntil = {};
    return update(*current);
}

std::optional<Task> TaskStore::duplicate(const QString &id, const QString &copyTitle) {
    const auto current = task(id);
    if (!m_open || !current)
        return std::nullopt;
    Task copy = *current;
    copy.id = newId();
    copy.title = copyTitle.trimmed().left(80);
    if (copy.title.isEmpty())
        copy.title = current->title.left(80);
    copy.completed = false;
    copy.completedAt = {};
    copy.savedAt = {};
    copy.notificationSent = false;
    copy.lastNotificationAt = {};
    copy.snoozedUntil = {};
    copy.timeEntries.clear();
    copy.focusDate.reset();
    copy.focusRank.reset();
    for (Subtask &sub : copy.subtasks)
        sub.id = newId();
    return add(copy);
}

std::optional<Task> TaskStore::setFocus(const QString &id, const std::optional<QString> &focusDate,
                                       const std::optional<int> &focusRank) {
    auto current = task(id);
    if (!m_open || !current)
        return std::nullopt;
    const auto pair = TopThree::validated(focusDate, focusRank);
    current->focusDate = pair.first;
    current->focusRank = pair.second;
    return update(*current);
}

int TaskStore::escalationWindow() const {
    bool ok = false;
    const int val = setting(QStringLiteral("escalationWindow"), QString::number(Escalation::defaultWindowSetting))
                        .toInt(&ok);
    return ok ? Escalation::normalizeWindowSetting(val) : Escalation::defaultWindowSetting;
}

void TaskStore::setEscalationWindow(int setting) {
    setSetting(QStringLiteral("escalationWindow"), QString::number(Escalation::normalizeWindowSetting(setting)));
}

QDateTime TaskStore::lastSweptAt() const {
    const QString text = setting(QStringLiteral("weeklySweep.lastSweptAt"));
    return text.isEmpty() ? QDateTime() : parseIsoDate(text);
}

void TaskStore::setLastSweptAt(const QDateTime &at) {
    setSetting(QStringLiteral("weeklySweep.lastSweptAt"), at.isValid() ? isoDate(at) : QString());
}

WeeklySweep::Reminder TaskStore::sweepReminder() const {
    WeeklySweep::Reminder out{false, 7, 9, 0};
    const QJsonObject obj = QJsonDocument::fromJson(setting(QStringLiteral("weeklySweep.reminder")).toUtf8()).object();
    if (obj.isEmpty())
        return out;
    const int weekday = obj.value(QStringLiteral("weekday")).toInt(7);
    const QTime t = QTime::fromString(obj.value(QStringLiteral("time")).toString(), QStringLiteral("HH:mm"));
    if (weekday < 1 || weekday > 7 || !t.isValid())
        return out;
    out.enabled = obj.value(QStringLiteral("enabled")).toBool(false);
    out.weekday = weekday;
    out.hour = t.hour();
    out.minute = t.minute();
    return out;
}

void TaskStore::setSweepReminder(const WeeklySweep::Reminder &reminder) {
    const int weekday = std::clamp(reminder.weekday, 1, 7);
    const QTime t(std::clamp(reminder.hour, 0, 23), std::clamp(reminder.minute, 0, 59));
    const QJsonObject obj{{QStringLiteral("enabled"), reminder.enabled},
                          {QStringLiteral("weekday"), weekday},
                          {QStringLiteral("time"), t.toString(QStringLiteral("HH:mm"))}};
    setSetting(QStringLiteral("weeklySweep.reminder"),
               QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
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
    m_inTransaction = true;
    for (const Task &freed : released)
        ok = ok && save(freed, QueueItem::Op::Update);
    m_inTransaction = false;
    // The trash keeps the task's waiting changes: should the delete never
    // be sent, as after a sign-in, they still upload what was edited.
    ok = ok && enqueue(id, QueueItem::Op::Delete, nullptr, deletedAt.toMSecsSinceEpoch());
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
        // The task keeps its stamps, so a delete of it that still waited
        // would not read as stale and would land after all: it goes.
        if (!run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ? AND operation = 'delete'"), {id})
            || !enqueue(id, QueueItem::Op::Create, &task, currentTime().toMSecsSinceEpoch()) || !write(task)
            || !run(QStringLiteral("DELETE FROM deleted_tasks WHERE id = ?"), {id}) || !db.commit()) {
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
    // Archiving deletes the server's copy. The delete carries the task as
    // it was archived, so that a copy edited elsewhere since is not
    // deleted, and takes the place of any change that still waited.
    for (const Task &task : going)
        ok = ok && run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ?"), {task.id})
             && enqueue(task.id, QueueItem::Op::Delete, &task, archivedAt.toMSecsSinceEpoch());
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
        // Back with a new stamp: once it is sent, a delete from its
        // archiving that still waited reads as stale and is dropped.
        Task task = m_archive[i].task;
        task.updatedAt = currentTime();
        QSqlDatabase db = QSqlDatabase::database(m_connection);
        if (!db.transaction()) {
            fail(db.lastError().text());
            return false;
        }
        if (!enqueue(id, QueueItem::Op::Create, &task, task.updatedAt.toMSecsSinceEpoch()) || !write(task)
            || !run(QStringLiteral("DELETE FROM archived_tasks WHERE id = ?"), {id}) || !db.commit()) {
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
    // For the sync: a task that leaves the matrix is deleted on the server
    // too, and its changes that still waited go with it; one that is new
    // or different is sent. The archive and the trash never sync.
    const qint64 at = currentTime().toMSecsSinceEpoch();
    QHash<QString, QByteArray> was;
    for (const Task &task : m_tasks)
        was.insert(task.id, encode(task));
    for (const QString &id : tasksBefore)
        if (ok && !tasksAfter.contains(id))
            ok = run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ?"), {id})
                 && enqueue(id, QueueItem::Op::Delete, nullptr, at);
    for (qsizetype i = 0; ok && i < next.tasks.size(); ++i) {
        const Task &task = next.tasks[i];
        if (was.value(task.id) != encode(task))
            ok = run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ? AND operation = 'delete'"), {task.id})
                 && enqueue(task.id, QueueItem::Op::Update, &task, at);
        ok = ok && write(task);
    }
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
    if (!save(*stopped, QueueItem::Op::Update))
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
            {key, value.isNull() ? QStringLiteral("") : value});
}

// --- The sync's side of the store. ---

namespace {

QString opName(QueueItem::Op op) {
    return op == QueueItem::Op::Create   ? QStringLiteral("create")
           : op == QueueItem::Op::Delete ? QStringLiteral("delete")
                                         : QStringLiteral("update");
}

} // namespace

QJsonObject SyncHistoryEntry::toJson() const {
    return {{"timestamp", static_cast<double>(timestamp)},
            {"status", status},
            {"pushedCount", pushedCount},
            {"pulledCount", pulledCount},
            {"conflictsResolved", conflictsResolved},
            {"failedCount", failedCount},
            {"errorMessage", errorMessage},
            {"duration", static_cast<double>(durationMs)},
            {"deviceId", deviceId},
            {"triggeredBy", triggeredBy}};
}

SyncHistoryEntry SyncHistoryEntry::fromJson(const QJsonObject &json) {
    SyncHistoryEntry entry;
    entry.timestamp = static_cast<qint64>(json.value("timestamp").toDouble());
    entry.status = json.value("status").toString();
    entry.pushedCount = json.value("pushedCount").toInt();
    entry.pulledCount = json.value("pulledCount").toInt();
    entry.conflictsResolved = json.value("conflictsResolved").toInt();
    entry.failedCount = json.value("failedCount").toInt();
    entry.errorMessage = json.value("errorMessage").toString();
    entry.durationMs = static_cast<qint64>(json.value("duration").toDouble());
    entry.deviceId = json.value("deviceId").toString();
    entry.triggeredBy = json.value("triggeredBy").toString();
    return entry;
}

bool TaskStore::atomically(const std::function<bool()> &body) {
    if (m_inTransaction)
        return body();
    QSqlDatabase db = QSqlDatabase::database(m_connection);
    if (!db.transaction()) {
        fail(db.lastError().text());
        return false;
    }
    m_inTransaction = true;
    const bool ok = body();
    m_inTransaction = false;
    if (!ok || !db.commit()) {
        db.rollback();
        return false;
    }
    return true;
}

bool TaskStore::enqueue(const QString &taskId, QueueItem::Op op, const Task *payload, qint64 atMs) {
    // One waiting write for a task is enough, since the newest holds all
    // of it. That keeps the queue of a device that never signs in from
    // growing with every edit.
    if (op != QueueItem::Op::Delete
        && !run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ? AND status = 'pending' "
                               "AND operation != 'delete'"),
                {taskId}))
        return false;
    return run(QStringLiteral("INSERT INTO sync_queue (task_id, operation, timestamp, payload) VALUES (?, ?, ?, ?)"),
               {taskId, opName(op), atMs,
                payload ? QVariant(QString::fromUtf8(encode(*payload))) : QVariant(QMetaType::fromType<QString>())});
}

bool TaskStore::save(const Task &task, QueueItem::Op op) {
    // The change and its place in the queue land together, or neither.
    return atomically([&] { return enqueue(task.id, op, &task, task.updatedAt.toMSecsSinceEpoch()) && write(task); });
}

QList<QueueItem> TaskStore::queue(bool failed) const {
    QList<QueueItem> items;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare(QStringLiteral("SELECT id, task_id, operation, timestamp, retry_count, payload, last_error, "
                                 "last_attempt_at FROM sync_queue WHERE status = ? ORDER BY id"));
    query.addBindValue(failed ? QStringLiteral("failed") : QStringLiteral("pending"));
    if (!m_open || !query.exec())
        return items;
    while (query.next()) {
        QueueItem item;
        item.id = query.value(0).toLongLong();
        item.taskId = query.value(1).toString();
        const QString op = query.value(2).toString();
        item.op = op == QLatin1String("create")   ? QueueItem::Op::Create
                  : op == QLatin1String("delete") ? QueueItem::Op::Delete
                                                  : QueueItem::Op::Update;
        item.timestamp = query.value(3).toLongLong();
        item.retryCount = query.value(4).toInt();
        if (!query.value(5).isNull())
            item.payload = Task::fromJson(QJsonDocument::fromJson(query.value(5).toString().toUtf8()).object());
        item.failed = failed;
        item.lastError = query.value(6).toString();
        item.lastAttemptAt = query.value(7).toLongLong();
        items << item;
    }
    return items;
}

QList<QueueItem> TaskStore::pendingQueue() const {
    return queue(false);
}

QList<QueueItem> TaskStore::failedQueue() const {
    return queue(true);
}

bool TaskStore::hasPending(const QString &id) const {
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare(QStringLiteral("SELECT 1 FROM sync_queue WHERE task_id = ? AND status = 'pending' LIMIT 1"));
    query.addBindValue(id);
    return m_open && query.exec() && query.next();
}

void TaskStore::markQueueItemDone(qint64 id) {
    if (m_open)
        run(QStringLiteral("DELETE FROM sync_queue WHERE id = ?"), {id});
}

void TaskStore::bumpQueueRetry(qint64 id, const QString &error, qint64 attemptAtMs, bool nowFailed) {
    if (!m_open)
        return;
    run(QStringLiteral("UPDATE sync_queue SET retry_count = retry_count + 1, last_error = ?, last_attempt_at = ?, "
                       "status = ?, failed_at = ? WHERE id = ?"),
        {error, attemptAtMs, nowFailed ? QStringLiteral("failed") : QStringLiteral("pending"),
         nowFailed ? QVariant(attemptAtMs) : QVariant(QMetaType::fromType<qint64>()), id});
}

TaskStore::QueueSummary TaskStore::queueSummary() const {
    QueueSummary summary;
    if (!m_open)
        return summary;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (!query.exec(QStringLiteral("SELECT status, COUNT(*), MIN(timestamp) FROM sync_queue GROUP BY status")))
        return summary;
    while (query.next()) {
        if (query.value(0).toString() == QLatin1String("failed")) {
            summary.failed = query.value(1).toInt();
        } else {
            summary.pending = query.value(1).toInt();
            summary.oldestPending = query.value(2).toLongLong();
        }
    }
    return summary;
}

void TaskStore::requeueFailed() {
    if (m_open)
        run(QStringLiteral("UPDATE sync_queue SET status = 'pending', retry_count = 0, last_attempt_at = NULL, "
                           "failed_at = NULL WHERE status = 'failed'"));
}

QString TaskStore::recoverFailedQueueItem(qint64 queueId, bool retry) {
    if (!m_open)
        return {};
    std::optional<QueueItem> target;
    for (const QueueItem &row : failedQueue()) {
        if (row.id == queueId) {
            target = row;
            break;
        }
    }
    if (!target)
        return QStringLiteral("missing");

    const QString taskId = target->taskId;
    const bool alreadyPending = hasPending(taskId);
    const auto current = task(taskId);
    const qint64 nowMs = currentTime().toMSecsSinceEpoch();

    QString outcome;
    bool movedToTrash = false;
    const bool ok = atomically([&] {
        if (!run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ? AND status = 'failed'"), {taskId}))
            return false;
        if (alreadyPending) {
            outcome = retry ? QStringLiteral("queued") : QStringLiteral("dismissed");
            return true;
        }
        if (retry) {
            if (!current && target->op != QueueItem::Op::Delete) {
                outcome = QStringLiteral("missing");
                return true;
            }
            if (current) {
                if (!enqueue(taskId, QueueItem::Op::Update, &*current, nowMs))
                    return false;
            } else {
                const Task *payloadPtr = target->payload ? &*target->payload : nullptr;
                if (!enqueue(taskId, QueueItem::Op::Delete, payloadPtr, target->timestamp))
                    return false;
            }
            outcome = QStringLiteral("queued");
            return true;
        }
        if (!current) {
            outcome = QStringLiteral("dismissed");
            return true;
        }
        if (!run(QStringLiteral("INSERT OR REPLACE INTO deleted_tasks (id, body, deleted_at) VALUES (?, ?, ?)"),
                 {taskId, QString::fromUtf8(encode(*current)), nowMs})
            || !run(QStringLiteral("DELETE FROM tasks WHERE id = ?"), {taskId})
            || !run(QStringLiteral("DELETE FROM archived_tasks WHERE id = ?"), {taskId}))
            return false;
        movedToTrash = true;
        outcome = QStringLiteral("trashed");
        return true;
    });
    if (!ok)
        return {};

    if (movedToTrash && current) {
        m_tasks.removeIf([&](const Task &t) { return t.id == taskId; });
        m_archive.removeIf([&](const ArchivedTask &a) { return a.task.id == taskId; });
        m_trash.removeIf([&](const DeletedTask &d) { return d.task.id == taskId; });
        m_trash << DeletedTask{*current, QDateTime::fromMSecsSinceEpoch(nowMs, QTimeZone::UTC)};
        forgetResurrectOnSight({taskId});
        emit remoteChanged({taskId});
    }
    emit changed();
    return outcome;
}

bool TaskStore::enqueueUpdate(const Task &task) {
    return m_open && enqueue(task.id, QueueItem::Op::Update, &task, currentTime().toMSecsSinceEpoch());
}

QStringList TaskStore::dropQueuedDeletes() {
    QStringList plain;
    if (!m_open)
        return plain;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (query.exec(QStringLiteral("SELECT DISTINCT task_id FROM sync_queue WHERE operation = 'delete' AND payload IS NULL")))
        while (query.next())
            plain << query.value(0).toString();
    query.finish();
    if (!run(QStringLiteral("DELETE FROM sync_queue WHERE operation = 'delete'")))
        return {};
    return plain;
}

bool TaskStore::upsertFromRemote(const Task &task) {
    if (!m_open || !write(task))
        return false;
    for (Task &existing : m_tasks)
        if (existing.id == task.id) {
            existing = task;
            return true;
        }
    m_tasks << task;
    return true;
}

bool TaskStore::deleteFromRemote(const QString &id) {
    if (!m_open || hasPending(id) || !run(QStringLiteral("DELETE FROM tasks WHERE id = ?"), {id}))
        return false;
    m_tasks.removeIf([&](const Task &task) { return task.id == id; });
    return true;
}

bool TaskStore::abandonToTrash(const QString &id, qint64 deletedAtMs) {
    const auto current = task(id);
    if (!m_open || !current || hasPending(id))
        return false;
    const bool moved = atomically([&] {
        return run(QStringLiteral("INSERT INTO deleted_tasks (id, body, deleted_at) VALUES (?, ?, ?)"),
                   {id, QString::fromUtf8(encode(*current)), deletedAtMs})
               && run(QStringLiteral("DELETE FROM tasks WHERE id = ?"), {id})
               && run(QStringLiteral("DELETE FROM sync_queue WHERE task_id = ?"), {id});
    });
    if (!moved)
        return false;
    m_tasks.removeIf([&](const Task &task) { return task.id == id; });
    m_trash << DeletedTask{*current, QDateTime::fromMSecsSinceEpoch(deletedAtMs, QTimeZone::UTC)};
    return true;
}

std::optional<qint64> TaskStore::tombstoneAtMs(const QString &id) const {
    for (const ArchivedTask &row : m_archive)
        if (row.task.id == id)
            return row.archivedAt.toMSecsSinceEpoch();
    for (const DeletedTask &row : m_trash)
        if (row.task.id == id)
            return row.deletedAt.toMSecsSinceEpoch();
    return std::nullopt;
}

bool TaskStore::removeTombstone(const QString &id) {
    if (!m_open || !tombstoneAtMs(id))
        return false;
    const bool gone = atomically([&] {
        return run(QStringLiteral("DELETE FROM archived_tasks WHERE id = ?"), {id})
               && run(QStringLiteral("DELETE FROM deleted_tasks WHERE id = ?"), {id});
    });
    if (!gone)
        return false;
    m_archive.removeIf([&](const ArchivedTask &row) { return row.task.id == id; });
    m_trash.removeIf([&](const DeletedTask &row) { return row.task.id == id; });
    return true;
}

std::optional<Task> TaskStore::buriedTask(const QString &id) const {
    for (const ArchivedTask &row : m_archive)
        if (row.task.id == id)
            return row.task;
    for (const DeletedTask &row : m_trash)
        if (row.task.id == id)
            return row.task;
    return std::nullopt;
}

bool TaskStore::isArchived(const QString &id) const {
    return std::any_of(m_archive.cbegin(), m_archive.cend(), [&](const ArchivedTask &row) { return row.task.id == id; });
}

bool TaskStore::restampIfUnchanged(const QString &id, qint64 fromMs, qint64 toMs) {
    auto current = task(id);
    if (!m_open || !current || current->updatedAt.toMSecsSinceEpoch() != fromMs)
        return false;
    current->updatedAt = QDateTime::fromMSecsSinceEpoch(toMs, QTimeZone::UTC);
    return upsertFromRemote(*current);
}

void TaskStore::announceRemote(const QStringList &ids) {
    if (!ids.isEmpty())
        emit remoteChanged(ids);
    emit changed();
}

QString TaskStore::deviceId() {
    QString id = setting(QStringLiteral("sync.deviceId"));
    if (id.isEmpty() && m_open) {
        id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        setSetting(QStringLiteral("sync.deviceId"), id);
    }
    return id;
}

QStringList TaskStore::resurrectOnSight() const {
    QStringList ids;
    for (const QJsonValue &id : QJsonDocument::fromJson(setting(QStringLiteral("sync.resurrect")).toUtf8()).array())
        ids << id.toString();
    return ids;
}

void TaskStore::rememberResurrectOnSight(const QStringList &ids) {
    QStringList all = resurrectOnSight();
    for (const QString &id : ids)
        if (!all.contains(id))
            all << id;
    setSetting(QStringLiteral("sync.resurrect"),
               QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(all)).toJson(QJsonDocument::Compact)));
}

void TaskStore::forgetResurrectOnSight(const QStringList &ids) {
    QStringList all = resurrectOnSight();
    for (const QString &id : ids)
        all.removeAll(id);
    setSetting(QStringLiteral("sync.resurrect"),
               QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(all)).toJson(QJsonDocument::Compact)));
}

void TaskStore::insertHistory(const SyncHistoryEntry &entry) {
    if (!m_open)
        return;
    run(QStringLiteral("INSERT INTO sync_history (timestamp, body) VALUES (?, ?)"),
        {entry.timestamp, QString::fromUtf8(QJsonDocument(entry.toJson()).toJson(QJsonDocument::Compact))});
    run(QStringLiteral("DELETE FROM sync_history WHERE id NOT IN (SELECT id FROM sync_history ORDER BY id DESC LIMIT 500)"));
}

QList<SyncHistoryEntry> TaskStore::history(int limit) const {
    QList<SyncHistoryEntry> entries;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    query.prepare(QStringLiteral("SELECT body FROM sync_history ORDER BY id DESC LIMIT ?"));
    query.addBindValue(limit);
    if (m_open && query.exec())
        while (query.next())
            entries << SyncHistoryEntry::fromJson(QJsonDocument::fromJson(query.value(0).toString().toUtf8()).object());
    return entries;
}

SyncHistoryStats TaskStore::historyStats() const {
    SyncHistoryStats stats;
    QSqlQuery query(QSqlDatabase::database(m_connection));
    if (!m_open || !query.exec(QStringLiteral("SELECT body FROM sync_history")))
        return stats;
    while (query.next()) {
        const SyncHistoryEntry entry =
            SyncHistoryEntry::fromJson(QJsonDocument::fromJson(query.value(0).toString().toUtf8()).object());
        ++stats.totalSyncs;
        if (entry.status == QLatin1String("success"))
            ++stats.successful;
        stats.pushed += entry.pushedCount;
        stats.pulled += entry.pulledCount;
    }
    return stats;
}

void TaskStore::clearHistory() {
    if (m_open)
        run(QStringLiteral("DELETE FROM sync_history"));
}

bool TaskStore::eraseTasks() {
    if (!m_open)
        return false;
    // The cursor says "everything up to here is on this device", so it
    // never outlives the tasks it describes.
    const bool erased = atomically([&] {
        return run(QStringLiteral("DELETE FROM tasks")) && run(QStringLiteral("DELETE FROM archived_tasks"))
               && run(QStringLiteral("DELETE FROM deleted_tasks")) && run(QStringLiteral("DELETE FROM sync_queue"))
               && run(QStringLiteral("DELETE FROM settings WHERE key IN ('sync.cursor', 'sync.resurrect', 'e2ee.cursor')"));
    });
    if (!erased)
        return false;
    m_tasks.clear();
    m_archive.clear();
    m_trash.clear();
    emit changed();
    return true;
}

bool TaskStore::clearSyncState() {
    if (!m_open)
        return false;
    return atomically([&] {
        return run(QStringLiteral("DELETE FROM sync_queue"))
               && run(QStringLiteral("DELETE FROM settings WHERE key IN ('sync.cursor', 'sync.resurrect', 'sync.contract', 'e2ee.cursor')"));
    });
}

bool TaskStore::eraseAllData() {
    if (!m_open)
        return false;
    const bool erased = atomically([&] {
        return run(QStringLiteral("DELETE FROM tasks")) && run(QStringLiteral("DELETE FROM archived_tasks"))
               && run(QStringLiteral("DELETE FROM deleted_tasks")) && run(QStringLiteral("DELETE FROM sync_queue"))
               && run(QStringLiteral("DELETE FROM sync_history"))
               && run(QStringLiteral("DELETE FROM settings WHERE key IN "
                                     "('smartViews', 'appPreferences', 'archiveSettings', "
                                     "'escalationWindow', 'weeklySweep.lastSweptAt', "
                                     "'weeklySweep.reminder', 'weeklySweep.reminderFired', "
                                     "'sync.cursor', 'sync.resurrect', 'sync.owner', 'sync.contract', "
                                     "'sync.auto', 'sync.intervalMinutes', 'e2ee.cursor', 'e2ee.pin')"));
    });
    if (!erased)
        return false;
    m_tasks.clear();
    m_archive.clear();
    m_trash.clear();
    m_views.clear();
    m_pinned.clear();
    loadArchiveSettings();
    emit dataErased();
    emit changed();
    return true;
}
