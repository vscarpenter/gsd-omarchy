#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <optional>

#include "smartview.h"
#include "task.h"

// The backup file every GSD client reads and writes: one JSON document with
// the tasks, the archive and the trash. The rules here are the shared ones
// (the web's lib/tasks/import-export.ts, GSDKit's TaskImporter, Android's
// Interchange.kt), and tests/fixtures/cross-platform holds files the other
// clients wrote.

// Whether completed tasks go to the archive by themselves, and how many
// days after they were completed. The apps offer 30, 60 and 90.
struct ArchiveSettings {
    bool enabled = false;
    int afterDays = 30;
    static bool offers(int days) { return days == 30 || days == 60 || days == 90; }
};

struct ArchivedTask {
    Task task;
    QDateTime archivedAt;
};

struct DeletedTask {
    Task task;
    QDateTime deletedAt;
};

// What a backup holds. A list that is not there says nothing about that
// store, and an import leaves it alone; an empty list says the store is empty.
struct Backup {
    QList<Task> tasks;
    std::optional<QList<ArchivedTask>> archivedTasks;
    std::optional<QList<DeletedTask>> deletedTasks;
    // How the device reminds, as the record the apps share: on or off, the
    // default offset, the quiet hours. Nothing when the file has none, or
    // one that does not read.
    std::optional<QJsonObject> notificationSettings;
    // Whether completed tasks are archived by themselves, and after how
    // many days, likewise.
    std::optional<QJsonObject> archiveSettings;
    // The custom smart views, each within its limits and a hundred at
    // most, and which views are pinned. Nothing when the file has no such
    // key, which is not the same as a file that has it empty.
    std::optional<QList<SmartView>> smartViews;
    std::optional<QStringList> pinnedViews;
};

struct BackupImport {
    enum class Problem { None, TooLarge, NotABackup };
    Problem problem = Problem::None;
    Backup backup;
    QString version;
    // Task rows, in any of the three lists, that did not read or broke a
    // limit. One bad row never refuses the rest.
    int skippedRows = 0;
    // The ids those rows named. A Replace must not take such a task for one
    // the backup leaves out, and delete it.
    QSet<QString> skippedIds;
};

namespace BackupFile {
constexpr qsizetype maxBytes = 10 * 1024 * 1024;
constexpr qsizetype maxTasks = 10000;
// Pretty-printed with sorted keys, as the iOS and Android exporters write it.
QByteArray write(const Backup &backup, const QDateTime &exportedAt);
// A date that goes with a row and does not read becomes now, rather than
// costing the row.
BackupImport read(const QByteArray &raw, const QDateTime &now);
} // namespace BackupFile

// Everything the store holds. A task id is in exactly one of the three.
struct StoreContents {
    QList<Task> tasks;
    QList<ArchivedTask> archive;
    QList<DeletedTask> trash;
};

struct ImportPlan {
    // A Replace that would restore nothing from a file that does list rows:
    // another app's export looks like that, and replacing with it would only
    // delete. Nothing is changed.
    bool refused = false;
    StoreContents contents;
    int imported = 0; // tasks that land in the matrix
    int removed = 0;  // tasks here that a Replace drops
};

namespace ImportPlanner {
// Adds the file's tasks beside what is here. A task whose id is taken gets a
// new one, and what points at it follows.
ImportPlan merge(const StoreContents &current, const BackupImport &file, const QDateTime &now);
// Makes the store what the file says. A task the file lists but that did not
// read is kept as it is here.
ImportPlan replace(const StoreContents &current, const BackupImport &file, const QDateTime &now);
} // namespace ImportPlanner
