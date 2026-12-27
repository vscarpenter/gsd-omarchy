#pragma once

#include <QList>
#include <QObject>
#include <functional>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <optional>

#include "backup.h"
#include "filepicker.h"
#include "notifier.h"
#include "reminders.h"
#include "waketimer.h"
#include "shelfmodel.h"
#include "task.h"
#include "smartview.h"
#include "tasklistmodel.h"
#include "taskstore.h"
#include "weeklysweep.h"

// What the window shows and does: the four quadrants' lists, which task is
// selected, and every action on a task. All changes go through the store.
class Backend : public QObject {
    Q_OBJECT
    // The four lists in display order: Do First, Schedule, Delegate, Eliminate.
    Q_PROPERTY(QList<QObject *> quadrants READ quadrants CONSTANT)
    // What is put away: completed tasks that were archived, and deleted
    // tasks in their 30 days. Each has a count to show beside its name.
    // The smart views: the pinned ones first, in their order, then the
    // built-in ones, then the user's own. Each has its id, its name (in
    // English for a built-in one; the window says those in the user's
    // language), how many tasks it shows, and whether it is built in and
    // pinned.
    Q_PROPERTY(QVariantList views READ views NOTIFY tasksChanged)
    // The view that is open, or none; its name; and its tasks, in the order
    // every filtered list has.
    Q_PROPERTY(QString viewId READ viewId WRITE setViewId NOTIFY viewChanged)
    Q_PROPERTY(QString viewName READ viewName NOTIFY viewChanged)
    Q_PROPERTY(QObject *viewTasks READ viewTasks CONSTANT)
    Q_PROPERTY(QObject *saved READ saved CONSTANT)
    Q_PROPERTY(QObject *archived READ archived CONSTANT)
    Q_PROPERTY(QObject *trashed READ trashed CONSTANT)
    // Live in-matrix search filter and summary counts for what is on screen.
    Q_PROPERTY(QString matrixSearch READ matrixSearch WRITE setMatrixSearch NOTIFY matrixSearchChanged)
    Q_PROPERTY(QVariantMap matrixCaption READ matrixCaption NOTIFY tasksChanged)
    // Due-soon escalation window in days: 0 (Off), 1, 2, 3, or 7.
    Q_PROPERTY(int escalationWindow READ escalationWindow WRITE setEscalationWindow NOTIFY escalationWindowChanged)
    // Today's top three picks, carry-over offer, and suggestions.
    Q_PROPERTY(QVariantList todayPicks READ todayPicks NOTIFY tasksChanged)
    Q_PROPERTY(bool todayHasFreeSlot READ todayHasFreeSlot NOTIFY tasksChanged)
    Q_PROPERTY(bool todayNeedsTidy READ todayNeedsTidy NOTIFY tasksChanged)
    Q_PROPERTY(QVariantMap todayCarryOver READ todayCarryOver NOTIFY tasksChanged)
    Q_PROPERTY(QVariantList todaySuggestions READ todaySuggestions NOTIFY tasksChanged)
    // Weekly sweep entry state, active sweep session card, and weekly reminder.
    Q_PROPERTY(int sweepCandidateCount READ sweepCandidateCount NOTIFY sweepChanged)
    Q_PROPERTY(bool sweepEntryShown READ sweepEntryShown NOTIFY sweepChanged)
    Q_PROPERTY(QVariantMap sweepCard READ sweepCard NOTIFY sweepChanged)
    Q_PROPERTY(bool sweepReminderEnabled READ sweepReminderEnabled WRITE setSweepReminderEnabled NOTIFY sweepReminderChanged)
    Q_PROPERTY(int sweepReminderWeekday READ sweepReminderWeekday WRITE setSweepReminderWeekday NOTIFY sweepReminderChanged)
    Q_PROPERTY(QString sweepReminderTime READ sweepReminderTime NOTIFY sweepReminderChanged)
    // Review dashboard metrics (7, 30, or 90 days) and device storage summary.
    Q_PROPERTY(int dashboardWindow READ dashboardWindow WRITE setDashboardWindow NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantMap dashboardStats READ dashboardStats NOTIFY dashboardChanged)
    Q_PROPERTY(QVariantMap storageSummary READ storageSummary NOTIFY tasksChanged)
    // Task currently open in the detail inspector, updated live on any task change.
    Q_PROPERTY(QString inspectedId READ inspectedId WRITE setInspectedId NOTIFY inspectedTaskChanged)
    Q_PROPERTY(QVariantMap inspectedTask READ inspectedTask NOTIFY inspectedTaskChanged)
    // Whether this device reminds of due tasks at all.
    Q_PROPERTY(bool remindersOn READ remindersOn WRITE setRemindersOn NOTIFY remindersOnChanged)
    // Whether reminders also come with the app closed, and whether this
    // run can arrange that at all.
    Q_PROPERTY(bool remindWhenClosed READ remindWhenClosed WRITE setRemindWhenClosed NOTIFY remindWhenClosedChanged)
    Q_PROPERTY(bool canRemindWhenClosed READ canRemindWhenClosed CONSTANT)
    // Whether completed tasks go to the archive by themselves, and how
    // many days after they were completed.
    Q_PROPERTY(bool autoArchive READ autoArchive WRITE setAutoArchive NOTIFY archiveSettingsChanged)
    Q_PROPERTY(int archiveAfterDays READ archiveAfterDays WRITE setArchiveAfterDays NOTIFY archiveSettingsChanged)
    // The offset a new task is written with, and the ones offered for it.
    Q_PROPERTY(int defaultReminder READ defaultReminder WRITE setDefaultReminder NOTIFY reminderSettingsChanged)
    Q_PROPERTY(QVariantList defaultReminderOffsets READ defaultReminderOffsets NOTIFY reminderSettingsChanged)
    // The hours no reminder comes in, as "HH:mm", or empty with none.
    Q_PROPERTY(QString quietStart READ quietStart NOTIFY reminderSettingsChanged)
    Q_PROPERTY(QString quietEnd READ quietEnd NOTIFY reminderSettingsChanged)
    Q_PROPERTY(QString selectedId READ selectedId WRITE select NOTIFY selectedIdChanged)
    Q_PROPERTY(bool showCompleted READ showCompleted WRITE setShowCompleted NOTIFY showCompletedChanged)
    Q_PROPERTY(int taskCount READ taskCount NOTIFY tasksChanged)
    // How many tasks have a timer running: with none, no clock needs to tick.
    Q_PROPERTY(int runningTimers READ runningTimers NOTIFY tasksChanged)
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
    // The days the editor's quick choices stand for, as year-month-day:
    // today, this week's Friday, next week's Monday. They move at midnight.
    Q_PROPERTY(QStringList duePresets READ duePresets NOTIFY todayChanged)

public:
    // Tests pass a picker that answers for the user. Without one there are
    // no file dialogs, and import and export say so.
    // The wake timer is what reminds with the app closed. Without one, as
    // when the tasks are kept in a file of the user's choosing, reminders
    // come only while the window is up.
    explicit Backend(TaskStore *store, FilePicker *picker = nullptr, Notifier *notifier = nullptr,
                     WakeTimer *wake = nullptr, QObject *parent = nullptr);

    QList<QObject *> quadrants() const;
    QObject *saved() { return &m_saved; }
    QObject *archived() { return &m_archived; }
    QObject *trashed() { return &m_trashed; }
    QString matrixSearch() const { return m_matrixSearch; }
    void setMatrixSearch(const QString &query);
    QVariantMap matrixCaption() const { return m_matrixCaption; }
    int escalationWindow() const { return m_store->escalationWindow(); }
    void setEscalationWindow(int days);
    QVariantList todayPicks() const;
    bool todayHasFreeSlot() const;
    bool todayNeedsTidy() const;
    QVariantMap todayCarryOver() const;
    QVariantList todaySuggestions() const;
    int sweepCandidateCount() const;
    bool sweepEntryShown() const;
    QVariantMap sweepCard() const;
    bool sweepReminderEnabled() const { return m_store->sweepReminder().enabled; }
    void setSweepReminderEnabled(bool on);
    int sweepReminderWeekday() const { return m_store->sweepReminder().weekday; }
    void setSweepReminderWeekday(int weekday);
    QString sweepReminderTime() const;
    Q_INVOKABLE QString setSweepReminderTime(const QString &hhmm);
    Q_INVOKABLE void checkSweepReminder();
    int dashboardWindow() const { return m_dashboardWindow; }
    void setDashboardWindow(int days);
    QVariantMap dashboardStats() const;
    QVariantMap storageSummary() const;
    QString inspectedId() const { return m_inspectedId; }
    void setInspectedId(const QString &id);
    QVariantMap inspectedTask() const;
    bool remindersOn() const { return m_store->reminderSettings().enabled; }
    void setRemindersOn(bool on);
    QVariantList views() const;
    QString viewId() const { return m_viewId; }
    void setViewId(const QString &id);
    QString viewName() const;
    QObject *viewTasks() const { return const_cast<TaskListModel *>(&m_viewList); }
    bool autoArchive() const { return m_store->archiveSettings().enabled; }
    void setAutoArchive(bool on);
    int archiveAfterDays() const { return m_store->archiveSettings().afterDays; }
    void setArchiveAfterDays(int days);
    int defaultReminder() const { return m_store->reminderSettings().defaultReminder; }
    void setDefaultReminder(int minutes);
    QVariantList defaultReminderOffsets() const;
    QString quietStart() const { return m_store->reminderSettings().quietStart.toString(QStringLiteral("HH:mm")); }
    QString quietEnd() const { return m_store->reminderSettings().quietEnd.toString(QStringLiteral("HH:mm")); }
    bool remindWhenClosed() const;
    void setRemindWhenClosed(bool on);
    bool canRemindWhenClosed() const { return m_wake != nullptr; }
    QString selectedId() const { return m_selectedId; }
    void select(const QString &id);
    bool showCompleted() const { return m_showCompleted; }
    void setShowCompleted(bool show);
    int taskCount() const { return m_store->tasks().size(); }
    int runningTimers() const;
    bool canUndo() const { return m_undone < m_history.size(); }
    bool canRedo() const { return m_undone > 0; }
    QString storeProblem() const;
    bool busy() const { return m_busy; }
    QVariantMap pendingImport() const;
    QStringList duePresets() const;
    // Due dates are counted from today, so the lists are worked out again
    // when the day has changed: at midnight, and when the window comes back
    // to the front after the machine has slept through one.
    Q_INVOKABLE void checkDay();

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
    // Adds the task the text describes, optionally forcing a quadrant (0..3).
    // An empty string when it was added, and otherwise why not.
    Q_INVOKABLE QString capture(const QString &text, int quadrantOverride = -1);
    // Multi-line clipboard batch capture (2 to 20 lines, validated up front).
    Q_INVOKABLE bool hasMultiLineClipboard() const;
    Q_INVOKABLE QString clipboardText() const;
    Q_INVOKABLE QString captureLines(const QString &multiLineText, int quadrantOverride = -1);

    Q_INVOKABLE void toggleCompleted(const QString &id);
    Q_INVOKABLE void toggleSubtask(const QString &taskId, const QString &subtaskId);
    Q_INVOKABLE void moveToQuadrant(const QString &id, int quadrant);
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void duplicateTask(const QString &id);
    Q_INVOKABLE void eraseLocalData();

    // Share / copy formatted task details.
    Q_INVOKABLE QString formatTaskDetails(const QString &id, const QString &language = {}) const;
    Q_INVOKABLE void copyTaskDetails(const QString &id);
    Q_INVOKABLE void copyText(const QString &text);
    Q_INVOKABLE bool isValidShareEmail(const QString &email) const;

    // Saved items: move an incomplete task out of the matrix, edit its note,
    // or bring it back with a chosen quadrant and optional due date.
    Q_INVOKABLE void moveToSaved(const QString &id);
    Q_INVOKABLE QString saveSavedNotes(const QString &id, const QString &notes);
    Q_INVOKABLE QString returnSavedToMatrix(const QString &id, int quadrant, const QString &dueDate,
                                            const QString &dueTime);

    // Due-soon escalation: mark a non-urgent task urgent in one stroke, or
    // preview where an editor draft would escalate.
    Q_INVOKABLE void markUrgent(const QString &id);
    Q_INVOKABLE int editorEscalationTarget(int quadrant, const QString &dueDate, bool completed, bool saved) const;

    // Today's top three picks.
    Q_INVOKABLE bool isPickedForToday(const QString &id) const;
    Q_INVOKABLE void toggleTodayPick(const QString &id);
    Q_INVOKABLE void addToToday(const QString &id);
    Q_INVOKABLE void removeFromToday(const QString &id);
    Q_INVOKABLE void moveTodayPick(const QString &id, int delta);
    Q_INVOKABLE void tidyToday();
    Q_INVOKABLE void dismissTodayTidy();
    Q_INVOKABLE QString todayCarryOverLabel(const QString &language = {}) const;

    // Weekly sweep session actions.
    Q_INVOKABLE void startSweep();
    Q_INVOKABLE void skipSweepCard();
    Q_INVOKABLE void finishSweep();
    Q_INVOKABLE void closeSweep();
    Q_INVOKABLE void sweepComplete();
    Q_INVOKABLE void sweepMarkUrgent();
    Q_INVOKABLE void sweepMoveToQuadrant(int quadrant);
    Q_INVOKABLE void sweepMoveToSaved();
    Q_INVOKABLE QString sweepSetDueDate(const QString &dueDate, const QString &dueTime);
    Q_INVOKABLE QString sweepReturnToMatrix(int quadrant, const QString &dueDate, const QString &dueTime);
    Q_INVOKABLE void sweepDelete();
    // Puts a completed task away in the archive, or every completed task.
    // Both can be undone, and both say what they did.
    Q_INVOKABLE void archive(const QString &id);
    Q_INVOKABLE void archiveCompleted();
    // Back among the tasks, from the archive or from the trash.
    Q_INVOKABLE void restoreArchived(const QString &id);
    Q_INVOKABLE void restoreTrashed(const QString &id);
    // Gone for good, with no undo: the window asks before it calls these.
    Q_INVOKABLE void deleteArchived(const QString &id);
    Q_INVOKABLE void deleteTrashed(const QString &id);
    Q_INVOKABLE void emptyTrash();
    // How a reminder's offset is said: -1 is no reminder, 0 at the due
    // time, and the rest so many minutes, hours or days before.
    Q_INVOKABLE QString reminderLabel(int minutes) const;
    // The tasks that could be made blockers of this one and whose title
    // has `query` in it, the first few: each with its id, its title,
    // whether it is completed, and whether it would close a circle, in
    // which case it is shown and cannot be picked. `chosen` are left out.
    Q_INVOKABLE QVariantList blockerChoices(const QString &taskId, const QStringList &chosen,
                                            const QString &query) const;
    // Sets the quiet hours from two times typed on the 24-hour clock, or
    // with both empty ends them. Returns what is wrong, or nothing when
    // they were taken.
    Q_INVOKABLE QString setQuietHours(const QString &start, const QString &end);
    // Two such times read back in the user's clock, or nothing when either
    // does not read. Takes the language so a binding follows a switch.
    Q_INVOKABLE QString describeQuietHours(const QString &start, const QString &end, const QString &language) const;
    // How long a task can be snoozed, as minutes and what to call them.
    // A task that is snoozed can also be woken, which is 0 minutes.
    Q_INVOKABLE QVariantList snoozeOptions(const QString &id) const;
    // Holds the task's reminders for so many minutes from now, or with 0
    // ends the snooze. It can be undone.
    Q_INVOKABLE void snooze(const QString &id, int minutes);
    // Up or down the open view's list.
    Q_INVOKABLE void moveInView(int delta);
    // Pins a view, or unpins it. Five are pinned at most, and it says so.
    Q_INVOKABLE void togglePin(const QString &id);
    // A custom view as its editor shows it, or a new one's blank form for
    // an id that is not there.
    Q_INVOKABLE QVariantMap view(const QString &id) const;
    // Saves a custom view from its editor's form, new when `id` is empty,
    // and opens it. Returns what is wrong, or nothing when it was saved.
    Q_INVOKABLE QString saveView(const QString &id, const QVariantMap &form);
    // Deletes a custom view. Not undone, so the window asks first.
    Q_INVOKABLE void deleteView(const QString &id);
    // Starts the task's timer, or stops the one that runs. Says what it
    // did, and can be undone.
    Q_INVOKABLE void toggleTimer(const QString &id);
    // Minutes as the apps say them: "< 1m", "45m", "2h", "2h 5m". Takes the
    // language so a binding follows a switch of it.
    Q_INVOKABLE QString formatMinutes(int minutes, const QString &language = {}) const;
    // The time by the app's clock, in milliseconds since 1970, for saying
    // how long a timer has run.
    Q_INVOKABLE double now() const { return static_cast<double>(m_store->currentTime().toMSecsSinceEpoch()); }
    // While this says a sync is signed in, nothing is archived by itself
    // but after a sync that finished: a task completed here may have been
    // taken up again on another device.
    void setSyncing(std::function<bool()> syncing) { m_syncing = std::move(syncing); }

    // The machine is going to sleep, or has woken: a wake is a moment to
    // look at the day and the reminders, which no timer counted meanwhile.
public slots:
    void sleeping(bool goingToSleep);
    // A button on a task's reminder was pressed, or the reminder itself,
    // which is the action "default".
    void reminderChosen(const QString &id, const QString &action);
    // A sync left this device as fresh as the server: the moment to
    // archive what has waited long enough.
    void syncedClean();

public:
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();

    // Arrow keys: up and down within a quadrant and on into the one above or
    // below, left and right across to the quadrant beside it.
    Q_INVOKABLE void moveSelection(int dx, int dy);

    // The palette's search: tasks still to do whose title, note, tags or
    // subtasks contain the text, whatever its case, soonest due first. At
    // most limit of them, as {id, title, detail, quadrant}.
    Q_INVOKABLE QVariantList find(const QString &query, int limit = 50) const;

    // The editor reads a task once, when it opens: its title, note, urgent,
    // important and tags (as one text), its due date as dueDate (year-month-
    // day, or empty) and dueTime (hours:minutes, or empty for all day), its
    // recurrence, and its subtasks as a list of {id, title, completed}.
    Q_INVOKABLE QVariantMap task(const QString &id) const;
    // Initial draft for the full new-task composer, seeded from any capture text
    // and optional quadrant override (0..3).
    Q_INVOKABLE QVariantMap blankTask(const QString &captureText = {}, int quadrantOverride = -1) const;
    // Creates a brand-new task from the full composer's draft.
    Q_INVOKABLE QString createTask(const QVariantMap &draft);
    // Saves a draft of the same shape. typedSubtask is text still sitting in
    // the editor's new-subtask field, which is added as if it had been. An
    // empty string when saved, and otherwise why not.
    Q_INVOKABLE QString save(const QString &id, const QVariantMap &draft);

    // How the editor reads a date and time back to the user as they type:
    // the date in full, and the time when there is one. Empty until the date
    // is one. The language is named so that a binding follows a switch.
    Q_INVOKABLE QString describeDue(const QString &date, const QString &time, const QString &language) const;
    // The day so many days from the one written, or from today when none is.
    Q_INVOKABLE QString shiftDate(const QString &date, int days) const;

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
    void todayChanged();
    void remindersOnChanged();
    void remindWhenClosedChanged();
    void reminderSettingsChanged();
    void archiveSettingsChanged();
    void escalationWindowChanged();
    void matrixSearchChanged();
    void sweepChanged();
    void sweepReminderChanged();
    void sweepReminderOpened();
    void dashboardChanged();
    void inspectedTaskChanged();
    void viewChanged();
    void backupExported(bool ok);
    // The reminder shown for this task was pressed: the window comes
    // forward with the task selected.
    void reminderOpened(const QString &id);

private:
    // Where a task is when it is not among the tasks.
    enum class Shelf { Trash, Archive };
    // One change to one task: how it was and how it is. With no before the
    // change brought the task in, new or from a shelf, and with no after it
    // sent it to one.
    struct Change {
        std::optional<Task> before;
        std::optional<Task> after;
        Shelf shelf = Shelf::Trash;
    };
    // What one keypress did, taken back and redone as one: completing a task
    // that repeats both completes it and adds the next.
    using Step = QList<Change>;
    void record(const Step &step);
    void record(const std::optional<Task> &before, const std::optional<Task> &after) { record(Step{{before, after}}); }
    void apply(const std::optional<Task> &from, const std::optional<Task> &to, Shelf shelf);
    // Drops the steps that touch tasks which are gone for good: there is
    // nothing left for them to take back.
    void forget(const QSet<QString> &ids);
    std::function<bool()> m_syncing;
    void refresh();
    void setBusy(bool busy);
    void backupRead(const QString &path, bool readable, const BackupImport &file);
    void writeBackup(const QUrl &url);
    int quadrantOf(const QString &id) const;

    TaskStore *m_store;
    FilePicker *m_picker;
    Notifier *m_notifier = nullptr;
    bool m_busy = false;
    std::optional<BackupImport> m_pending;
    QString m_pendingName;
    TaskListModel m_lists[4];
    ShelfModel m_saved;
    ShelfModel m_archived;
    void applyWake();
    ReminderScheduler *m_reminders = nullptr;
    WakeTimer *m_wake = nullptr;
    ShelfModel m_trashed;
    QString m_selectedId;
    QString m_viewId;
    QString m_matrixSearch;
    QVariantMap m_matrixCaption;
    TaskListModel m_viewList;
    std::optional<SmartView> smartView(const QString &id) const;
    bool m_showCompleted = true;
    bool m_tidyDismissed = false;
    int m_dashboardWindow = 7;
    QString m_inspectedId;
    std::optional<SweepSession> m_sweep;
    QTimer m_sweepTimer;
    void armSweepReminder();
    void advanceSweep();
    void settleSweep();
    QString populateFromDraft(Task &edited, const Task *current, const QVariantMap &draft) const;
    std::optional<QDateTime> parseEditorDue(const QDateTime &existing, const QString &dateText,
                                            const QString &timeText, QString *problemOut) const;
    QList<Step> m_history;
    // How many steps from the end of m_history are currently undone.
    qsizetype m_undone = 0;
    QDate m_today;
    QTimer m_midnight;
    // Archives what the setting says is due, and returns how many went.
    // It is a step that can be undone, except at the start, when there
    // is nothing yet for it to come after.
    enum class Sweep { AtStart, ByItself, AfterSync };
    int sweepArchive(Sweep how);
};
