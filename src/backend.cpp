#include "backend.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThreadPool>
#include <algorithm>
#include <memory>

#include "captureparser.h"

namespace {

// Within a quadrant: what is still to do first, soonest due on top and then
// newest; what is done below it, most recently finished on top.
bool before(const Task &a, const Task &b) {
    if (a.completed != b.completed)
        return !a.completed;
    if (a.completed) {
        if (a.completedAt != b.completedAt)
            return a.completedAt.isValid() && (!b.completedAt.isValid() || a.completedAt > b.completedAt);
    } else if (a.dueDate != b.dueDate) {
        return a.dueDate.isValid() && (!b.dueDate.isValid() || a.dueDate < b.dueDate);
    }
    if (a.createdAt != b.createdAt)
        return a.createdAt > b.createdAt;
    return a.id < b.id;
}

} // namespace

Backend::Backend(TaskStore *store, FilePicker *picker, QObject *parent)
    : QObject(parent), m_store(store), m_picker(picker) {
    if (m_picker) {
        connect(m_picker, &FilePicker::openSelected, this, &Backend::readBackup);
        connect(m_picker, &FilePicker::saveSelected, this, &Backend::writeBackup);
        connect(m_picker, &FilePicker::failed, this, &Backend::problem);
    }
    m_showCompleted = m_store->setting(QStringLiteral("showCompleted"), QStringLiteral("1")) != QLatin1String("0");
    connect(m_store, &TaskStore::changed, this, &Backend::refresh);
    refresh();
}

QList<QObject *> Backend::quadrants() const {
    QList<QObject *> lists;
    for (const TaskListModel &list : m_lists)
        lists << const_cast<TaskListModel *>(&list);
    return lists;
}

QString Backend::storeProblem() const {
    return m_store->isOpen() ? QString() : tr("Your tasks could not be opened: %1").arg(m_store->error());
}

void Backend::refresh() {
    QList<Task> sorted[4];
    for (const Task &task : m_store->tasks()) {
        // A saved item is kept outside the matrix.
        if (task.savedAt.isValid() || (task.completed && !m_showCompleted))
            continue;
        sorted[static_cast<int>(task.quadrant())] << task;
    }

    // Where the selection sat, to land beside it should its task be gone.
    const int was = quadrantOf(m_selectedId);
    const int row = was < 0 ? -1 : m_lists[was].indexOf(m_selectedId);

    for (int i = 0; i < 4; ++i) {
        std::sort(sorted[i].begin(), sorted[i].end(), before);
        m_lists[i].setTasks(sorted[i]);
    }
    emit tasksChanged();

    if (!m_selectedId.isEmpty() && quadrantOf(m_selectedId) < 0) {
        const QList<Task> &left = m_lists[was].tasks();
        select(left.isEmpty() ? QString() : left[std::min<qsizetype>(row, left.size() - 1)].id);
    }
}

int Backend::quadrantOf(const QString &id) const {
    if (!id.isEmpty())
        for (int i = 0; i < 4; ++i)
            if (m_lists[i].indexOf(id) >= 0)
                return i;
    return -1;
}

void Backend::select(const QString &id) {
    if (m_selectedId == id)
        return;
    m_selectedId = id;
    emit selectedIdChanged();
}

void Backend::setShowCompleted(bool show) {
    if (m_showCompleted == show)
        return;
    m_showCompleted = show;
    m_store->setSetting(QStringLiteral("showCompleted"), show ? QStringLiteral("1") : QStringLiteral("0"));
    emit showCompletedChanged();
    refresh();
}

QVariantMap Backend::preview(const QString &text) const {
    const ParsedCapture parsed = CaptureParser::parse(text);
    return {{"title", parsed.title},
            {"quadrant", static_cast<int>(quadrantFor(parsed.urgent, parsed.important))},
            {"tags", parsed.tags}};
}

QString Backend::capture(const QString &text) {
    if (!m_store->isOpen())
        return storeProblem();
    const ParsedCapture parsed = CaptureParser::parse(text);
    if (parsed.title.isEmpty())
        return tr("Type a title first");
    if (parsed.title.size() > 80)
        return tr("A title can be 80 characters at most");
    Task draft;
    draft.title = parsed.title;
    draft.urgent = parsed.urgent;
    draft.important = parsed.important;
    draft.tags = parsed.tags;
    // Links leave the title for the note, each on its own line, as typed.
    draft.description = parsed.urls.join(QLatin1Char('\n'));
    if (draft.description.size() > 600)
        return tr("A note can be 600 characters at most");
    const auto added = m_store->add(draft);
    if (!added)
        return tr("This task could not be saved");
    record(std::nullopt, added);
    select(added->id);
    return {};
}

void Backend::toggleCompleted(const QString &id) {
    const auto current = m_store->task(id);
    if (!current)
        return;
    if (const auto changed = m_store->setCompleted(id, !current->completed))
        record(current, changed);
}

void Backend::moveToQuadrant(const QString &id, int quadrant) {
    const auto current = m_store->task(id);
    if (!current || quadrant < 0 || quadrant > 3 || static_cast<int>(current->quadrant()) == quadrant)
        return;
    if (const auto changed = m_store->setQuadrant(id, static_cast<Quadrant>(quadrant)))
        record(current, changed);
}

void Backend::remove(const QString &id) {
    const auto current = m_store->task(id);
    if (!current || !m_store->remove(id))
        return;
    record(current, std::nullopt);
    emit notice(tr("Deleted \"%1\". Ctrl+Z brings it back.").arg(current->title));
}

void Backend::record(const std::optional<Task> &before, const std::optional<Task> &after) {
    // A new step drops whatever was undone: there is no redoing past it.
    m_history.resize(m_history.size() - m_undone);
    m_undone = 0;
    m_history << Step{before, after};
    // Plenty for a session, and it keeps a long one from growing without end.
    if (m_history.size() > 200)
        m_history.removeFirst();
    emit historyChanged();
}

void Backend::apply(const std::optional<Task> &from, const std::optional<Task> &to) {
    if (!to) {
        m_store->remove(from->id);
    } else if (!from) {
        // The task this step made or deleted is in the trash meanwhile.
        if (m_store->restore(to->id))
            select(to->id);
    } else {
        Task task = *to;
        if (m_store->update(task))
            select(task.id);
    }
}

void Backend::undo() {
    if (!canUndo())
        return;
    const Step step = m_history[m_history.size() - 1 - m_undone];
    ++m_undone;
    apply(step.after, step.before);
    emit historyChanged();
}

void Backend::redo() {
    if (!canRedo())
        return;
    --m_undone;
    const Step step = m_history[m_history.size() - 1 - m_undone];
    apply(step.before, step.after);
    emit historyChanged();
}

void Backend::moveSelection(int dx, int dy) {
    int quadrant = quadrantOf(m_selectedId);
    if (quadrant < 0) {
        // Nothing selected yet: any arrow lands on the first task there is.
        for (const TaskListModel &list : m_lists) {
            if (list.count() > 0) {
                select(list.tasks().first().id);
                return;
            }
        }
        return;
    }
    const int row = m_lists[quadrant].indexOf(m_selectedId);
    if (dy != 0) {
        const int next = row + (dy > 0 ? 1 : -1);
        if (next >= 0 && next < m_lists[quadrant].count()) {
            select(m_lists[quadrant].tasks()[next].id);
            return;
        }
        // Off the end of a list: on into the quadrant above or below.
        const int other = quadrant + (dy > 0 ? 2 : -2);
        if (other < 0 || other > 3 || m_lists[other].count() == 0)
            return;
        const QList<Task> &tasks = m_lists[other].tasks();
        select(dy > 0 ? tasks.first().id : tasks.last().id);
        return;
    }
    if (dx != 0) {
        const bool onTheLeft = quadrant % 2 == 0;
        if (onTheLeft != (dx > 0))
            return;
        const int other = quadrant + (dx > 0 ? 1 : -1);
        if (m_lists[other].count() == 0)
            return;
        select(m_lists[other].tasks()[std::min(row, m_lists[other].count() - 1)].id);
    }
}

QVariantList Backend::find(const QString &query, int limit) const {
    // The whole trimmed text as one piece, as every GSD client searches.
    const QString needle = query.trimmed().toLower();
    if (needle.isEmpty())
        return {};
    QList<Task> found;
    for (const Task &task : m_store->tasks()) {
        if (task.completed || task.savedAt.isValid())
            continue;
        bool matches = task.title.toLower().contains(needle) || task.description.toLower().contains(needle);
        for (qsizetype i = 0; !matches && i < task.tags.size(); ++i)
            matches = task.tags[i].toLower().contains(needle);
        for (qsizetype i = 0; !matches && i < task.subtasks.size(); ++i)
            matches = task.subtasks[i].title.toLower().contains(needle);
        if (matches)
            found << task;
    }
    std::sort(found.begin(), found.end(), before);
    QVariantList results;
    for (qsizetype i = 0; i < found.size() && i < limit; ++i) {
        QStringList tags;
        for (const QString &tag : found[i].tags)
            tags << QLatin1Char('#') + tag;
        results << QVariantMap{{"id", found[i].id},
                               {"title", found[i].title},
                               {"detail", tags.join(QLatin1Char(' '))},
                               {"quadrant", static_cast<int>(found[i].quadrant())}};
    }
    return results;
}

QVariantMap Backend::task(const QString &id) const {
    const auto current = m_store->task(id);
    if (!current)
        return {};
    return {{"id", current->id},
            {"title", current->title},
            {"note", current->description},
            {"urgent", current->urgent},
            {"important", current->important},
            {"tags", current->tags.join(QStringLiteral(", "))}};
}

QString Backend::save(const QString &id, const QString &title, const QString &note, bool urgent, bool important,
                      const QString &tags) {
    const auto current = m_store->task(id);
    if (!current)
        return tr("This task is no longer here");
    Task edited = *current;
    edited.title = title.trimmed();
    edited.description = note.trimmed();
    edited.urgent = urgent;
    edited.important = important;
    // Tags are typed apart by commas or spaces, with or without the hash.
    static const QRegularExpression separators(QStringLiteral("[,\\s]+"));
    QStringList typed = tags.split(separators, Qt::SkipEmptyParts);
    for (QString &tag : typed)
        if (tag.startsWith(QLatin1Char('#')))
            tag.remove(0, 1);
    edited.tags = TaskValidator::normalizeTags(typed);

    if (edited.title.isEmpty())
        return tr("Type a title first");
    if (edited.title.size() > 80)
        return tr("A title can be 80 characters at most");
    if (edited.description.size() > 600)
        return tr("A note can be 600 characters at most");
    if (edited.tags.size() > 20)
        return tr("A task can have 20 tags at most");
    for (const QString &tag : edited.tags)
        if (tag.size() > 30)
            return tr("A tag can be 30 characters at most");

    const auto stored = m_store->update(edited);
    if (!stored)
        return tr("This task could not be saved");
    record(current, stored);
    return {};
}

void Backend::setBusy(bool busy) {
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged();
}

QVariantMap Backend::pendingImport() const {
    if (!m_pending)
        return {};
    // What a Replace would do, worked out without doing it.
    const ImportPlan replaced = ImportPlanner::replace(m_store->contents(), *m_pending, m_store->currentTime());
    return {{"file", m_pendingName},
            {"tasks", static_cast<int>(m_pending->backup.tasks.size())},
            {"skipped", m_pending->skippedRows},
            {"leftOut", m_pending->leftOut},
            {"removes", replaced.removed},
            {"replaceRefused", replaced.refused}};
}

void Backend::chooseImport() {
    if (m_busy)
        return;
    if (!m_store->isOpen())
        emit problem(storeProblem());
    else if (!m_picker)
        emit problem(tr("There is no file dialog to choose a backup with"));
    else
        m_picker->openBackup();
}

void Backend::chooseExport() {
    if (m_busy)
        return;
    if (!m_store->isOpen()) {
        emit problem(storeProblem());
        return;
    }
    if (!m_picker) {
        emit problem(tr("There is no file dialog to choose a backup with"));
        return;
    }
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString folder = QDir(documents).exists() ? documents : QDir::homePath();
    const QString day = m_store->currentTime().toLocalTime().date().toString(Qt::ISODate);
    m_picker->saveBackup(QUrl::fromLocalFile(folder + QStringLiteral("/gsd-backup-%1.json").arg(day)));
}

void Backend::readBackup(const QUrl &url) {
    if (m_busy)
        return;
    setBusy(true);
    const QString path = url.toLocalFile();
    const QDateTime now = m_store->currentTime();
    // A large backup takes a moment to read, so it is read off the window's
    // thread. The lock keeps the app alive until the answer is back, and it
    // is let go on the window's thread, with the answer.
    QPointer<Backend> self(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    QThreadPool::globalInstance()->start([self, path, now, lock = std::move(lock)]() mutable {
        QFile file(path);
        const bool readable = file.open(QIODevice::ReadOnly);
        BackupImport read;
        if (readable && file.size() > BackupFile::maxBytes)
            read.problem = BackupImport::Problem::TooLarge;
        else if (readable)
            read = BackupFile::read(file.readAll(), now);
        QMetaObject::invokeMethod(qApp, [self, path, readable, read, lock = std::move(lock)] {
            if (self)
                self->backupRead(path, readable, read);
        });
    });
}

void Backend::backupRead(const QString &path, bool readable, const BackupImport &file) {
    setBusy(false);
    if (!readable) {
        emit problem(tr("This file could not be read"));
    } else if (file.problem == BackupImport::Problem::TooLarge) {
        emit problem(tr("This file is too large to import: a backup can be 10 MB and 10,000 tasks at most"));
    } else if (file.problem == BackupImport::Problem::NotABackup) {
        emit problem(tr("This file is not a GSD backup"));
    } else {
        m_pending = file;
        m_pendingName = QFileInfo(path).fileName();
        emit pendingImportChanged();
    }
}

void Backend::cancelImport() {
    if (!m_pending)
        return;
    m_pending.reset();
    emit pendingImportChanged();
}

void Backend::applyImport(bool replace) {
    if (!m_pending)
        return;
    const BackupImport file = *m_pending;
    m_pending.reset();
    emit pendingImportChanged();

    bool applied = false;
    const ImportPlan plan = m_store->importBackup(file, replace, &applied);
    if (plan.refused) {
        emit problem(tr("Nothing in this file can be restored, so nothing was replaced"));
        return;
    }
    if (!applied) {
        emit problem(tr("The import could not be saved, so nothing was changed"));
        return;
    }
    // The steps before the import describe tasks that may be gone or renamed.
    m_history.clear();
    m_undone = 0;
    emit historyChanged();

    QStringList said{tr("%Ln tasks imported.", "", plan.imported)};
    if (file.skippedRows > 0)
        said << tr("%Ln rows could not be read and were left out.", "", file.skippedRows);
    if (file.leftOut)
        said << tr("Smart views and settings were left out: this app does not have them yet.");
    emit notice(said.join(QLatin1Char(' ')));
}

void Backend::writeBackup(const QUrl &url) {
    if (m_busy)
        return;
    setBusy(true);
    const QString path = url.toLocalFile();
    const Backup backup = m_store->backup();
    const QDateTime now = m_store->currentTime();
    QPointer<Backend> self(this);
    auto lock = std::make_shared<QEventLoopLocker>();
    QThreadPool::globalInstance()->start([self, path, backup, now, lock = std::move(lock)]() mutable {
        const QByteArray bytes = BackupFile::write(backup, now);
        // Written beside the target and moved into place, so a failure part
        // way never leaves half a backup, or half of the one it replaces.
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        const bool saved = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
        const QString error = saved ? QString() : file.errorString();
        const int count = static_cast<int>(backup.tasks.size());
        QMetaObject::invokeMethod(qApp, [self, path, saved, error, count, lock = std::move(lock)] {
            if (!self)
                return;
            self->setBusy(false);
            if (saved)
                emit self->notice(tr("%Ln tasks exported to %1.", "", count).arg(QFileInfo(path).fileName()));
            else
                emit self->problem(tr("The backup could not be saved: %1").arg(error));
        });
    });
}
