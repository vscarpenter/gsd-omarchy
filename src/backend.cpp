#include "backend.h"

#include <QRegularExpression>
#include <algorithm>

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

Backend::Backend(TaskStore *store, QObject *parent) : QObject(parent), m_store(store) {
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
