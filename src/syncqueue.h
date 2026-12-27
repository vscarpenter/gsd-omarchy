#pragma once

#include "task.h"

#include <QJsonObject>
#include <QString>
#include <optional>

// One change that waits to be sent to the server. Every change made on
// this device queues one in the same stroke as the change itself, signed
// in or not: the queue is also how a first sign-in uploads what is here.
struct QueueItem {
    enum class Op { Create, Update, Delete };

    qint64 id = 0;
    QString taskId;
    Op op = Op::Update;
    // When it was queued, in milliseconds since 1970.
    qint64 timestamp = 0;
    int retryCount = 0;
    // The task as it was when queued. A delete has none, but for an
    // archive's, which carries the task as it was archived.
    std::optional<Task> payload;
    // Given up on after five tries, and kept until it is tried again.
    bool failed = false;
    QString lastError;
    // 0 when it was never tried.
    qint64 lastAttemptAt = 0;
};

// What one run of the sync did, as every GSD app records it.
struct SyncHistoryEntry {
    qint64 timestamp = 0;
    QString status; // "success", "partial" or "error"
    int pushedCount = 0;
    int pulledCount = 0;
    int conflictsResolved = 0;
    int failedCount = 0;
    QString errorMessage;
    qint64 durationMs = 0;
    QString deviceId;
    QString triggeredBy; // "user" or "auto"

    QJsonObject toJson() const;
    static SyncHistoryEntry fromJson(const QJsonObject &json);
};

// Totals across all retained sync history runs.
struct SyncHistoryStats {
    int totalSyncs = 0;
    int successful = 0;
    int pushed = 0;
    int pulled = 0;
};
