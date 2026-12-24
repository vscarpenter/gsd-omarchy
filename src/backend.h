#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <optional>

#include "backup.h"
#include "filepicker.h"
#include "task.h"
#include "tasklistmodel.h"
#include "taskstore.h"

// What the window shows and does: the four quadrants' lists, which task is
// selected, and every action on a task. All changes go through the store.
class Backend : public QObject {
    Q_OBJECT
    // The four lists in display order: Do First, Schedule, Delegate, Eliminate.
    Q_PROPERTY(QList<QObject *> quadrants READ quadrants CONSTANT)
    Q_PROPERTY(QString selectedId READ selectedId WRITE select NOTIFY selectedIdChanged)
    Q_PROPERTY(bool showCompleted READ showCompleted WRITE setShowCompleted NOTIFY showCompletedChanged)
    Q_PROPERTY(int taskCount READ taskCount NOTIFY tasksChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY historyChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY historyChanged)
    // Why the tasks could not be opened; empty when all is well.
    Q_PROPERTY(QString storeProblem READ storeProblem CONSTANT)
    // A backup is being read or written, off the window's thread.
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // The backup that was picked and read, waiting on the choice between
    // merging and replacing: its file name, what it holds, and what a
    // Replace would remove. Empty when there is none.
    Q_PROPERTY(QVariantMap pendingImport READ pendingImport NOTIFY pendingImportChanged)

public:
    // Tests pass a picker that answers for the user. Without one there are
    // no file dialogs, and import and export say so.
    explicit Backend(TaskStore *store, FilePicker *picker = nullptr, QObject *parent = nullptr);

    QList<QObject *> quadrants() const;
    QString selectedId() const { return m_selectedId; }
    void select(const QString &id);
    bool showCompleted() const { return m_showCompleted; }
    void setShowCompleted(bool show);
    int taskCount() const { return m_store->tasks().size(); }
    bool canUndo() const { return m_undone < m_history.size(); }
    bool canRedo() const { return m_undone > 0; }
    QString storeProblem() const;
    bool busy() const { return m_busy; }
    QVariantMap pendingImport() const;

    // Each asks for a file first. An import then waits, as pendingImport,
    // for applyImport or cancelImport; nothing changes until then.
    // Reads a backup that was already chosen, as when one is named on the
    // command line. It waits for the same choice as one picked in the dialog.
    void readBackup(const QUrl &url);
    Q_INVOKABLE void chooseImport();
    Q_INVOKABLE void chooseExport();
    Q_INVOKABLE void applyImport(bool replace);
    Q_INVOKABLE void cancelImport();

    // What the capture bar would make of this text: its title, the quadrant
    // (0 to 3) and the tags. A pure function of the text, so a binding on
    // the field's text stays current.
    Q_INVOKABLE QVariantMap preview(const QString &text) const;
    // Adds the task the text describes. An empty string when it was added,
    // and otherwise why not, for the bar to show while the text stays put.
    Q_INVOKABLE QString capture(const QString &text);

    Q_INVOKABLE void toggleCompleted(const QString &id);
    Q_INVOKABLE void moveToQuadrant(const QString &id, int quadrant);
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();

    // Arrow keys: up and down within a quadrant and on into the one above or
    // below, left and right across to the quadrant beside it.
    Q_INVOKABLE void moveSelection(int dx, int dy);

    // The palette's search: tasks still to do whose title, note, tags or
    // subtasks contain the text, whatever its case, soonest due first. At
    // most limit of them, as {id, title, detail, quadrant}.
    Q_INVOKABLE QVariantList find(const QString &query, int limit = 50) const;

    // The editor reads a task once, when it opens, and saves it whole.
    Q_INVOKABLE QVariantMap task(const QString &id) const;
    // An empty string when saved, and otherwise why not.
    Q_INVOKABLE QString save(const QString &id, const QString &title, const QString &note, bool urgent,
                             bool important, const QString &tags);

signals:
    void selectedIdChanged();
    void showCompletedChanged();
    void tasksChanged();
    void historyChanged();
    // Something the window says once and lets fade: what was just deleted.
    void notice(const QString &text);
    // Something that went wrong, which stays in the window until the next try.
    void problem(const QString &text);
    void busyChanged();
    void pendingImportChanged();

private:
    // One step the user can take back: the task before and after it. A step
    // with no before made the task, and one with no after deleted it.
    struct Step {
        std::optional<Task> before;
        std::optional<Task> after;
    };
    void record(const std::optional<Task> &before, const std::optional<Task> &after);
    void apply(const std::optional<Task> &from, const std::optional<Task> &to);
    void refresh();
    void setBusy(bool busy);
    void backupRead(const QString &path, bool readable, const BackupImport &file);
    void writeBackup(const QUrl &url);
    int quadrantOf(const QString &id) const;

    TaskStore *m_store;
    FilePicker *m_picker;
    bool m_busy = false;
    std::optional<BackupImport> m_pending;
    QString m_pendingName;
    TaskListModel m_lists[4];
    QString m_selectedId;
    bool m_showCompleted = true;
    QList<Step> m_history;
    // How many steps from the end of m_history are currently undone.
    qsizetype m_undone = 0;
};
