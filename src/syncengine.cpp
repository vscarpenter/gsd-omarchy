#include "syncengine.h"

#include "taskstore.h"
#include "timetracking.h"
#include "wire.h"

#include <QThread>
#include <algorithm>

namespace {

constexpr int maxRemoteTasks = 10000;
constexpr qint64 backoffMs[] = {5000, 10000, 30000, 60000, 300000};

// The three fields a pull merge looks at.
struct MergeRow {
    qint64 updatedAt = 0;
    std::optional<QString> focusDate;
    std::optional<int> focusRank;
    QDateTime savedAt;
    bool picked() const { return focusDate && focusRank; }
};
enum class PullAction { None, Insert, TakeRemote, CopyFields };
struct PullMerge {
    PullAction action = PullAction::None;
    bool conflict = false;
    MergeRow row;
};

MergeRow rowOf(const Task &task) {
    return {task.updatedAt.toMSecsSinceEpoch(), task.focusDate, task.focusRank, task.savedAt};
}

// One pulled record against this device's copy. Under an older contract
// a record of the same version is taken, and a copy that is newer here
// takes only the fields the older build never read.
PullMerge pullMerge(int storedContract, const std::optional<MergeRow> &local, const MergeRow &remote) {
    if (!local)
        return {PullAction::Insert, false, remote};
    if (remote.updatedAt > local->updatedAt)
        return {PullAction::TakeRemote, true, remote};
    const bool backfill = storedContract < SyncEngine::pullContractVersion;
    if (backfill && remote.updatedAt == local->updatedAt)
        return {PullAction::TakeRemote, false, remote};
    if (!backfill || remote.updatedAt >= local->updatedAt)
        return {PullAction::None, false, *local};
    const bool copyFocus = !local->picked() && remote.picked();
    const bool copySaved = storedContract < 3 && !local->savedAt.isValid() && remote.savedAt.isValid();
    if (!copyFocus && !copySaved)
        return {PullAction::None, false, *local};
    MergeRow merged = *local;
    if (copyFocus) {
        merged.focusDate = remote.focusDate;
        merged.focusRank = remote.focusRank;
    }
    if (copySaved)
        merged.savedAt = remote.savedAt;
    return {PullAction::CopyFields, false, merged};
}

} // namespace

SyncEngine::SyncEngine(SyncRemote &remote, StoreGate gate, std::function<QDateTime()> clock,
                       std::function<QString()> ownerId, int throttleMs, E2eeSyncContext *e2ee)
    : m_remote(remote), m_gate(std::move(gate)), m_clock(std::move(clock)), m_ownerId(std::move(ownerId)),
      m_throttleMs(throttleMs), m_e2ee(e2ee) {}

SyncResult SyncEngine::run(bool triggeredByUser) {
    const QDateTime startedAt = m_clock();
    SyncResult result;
    int pushFailures = 0;
    m_touched.clear();
    try {
        const QString owner = m_ownerId();
        if (owner.isEmpty())
            throw NotSignedIn();

        std::optional<ActiveE2ee> activeE2ee;
        if (m_e2ee && m_e2ee->keyStore) {
            const QJsonObject statusResp = m_remote.fetchVaultStatus();
            const auto pin = store([&](TaskStore &s) { return E2eeStateEvaluator::loadPin(s, owner); });
            const auto storedKey = m_e2ee->keyStore->load(owner);
            const E2eeStatus e2eeStatus = E2eeStateEvaluator::evaluate(owner, statusResp, pin, storedKey);
            result.e2eeState = e2eeStatus.stateName();
            if (m_e2ee->onStatusEvaluated)
                m_e2ee->onStatusEvaluated(e2eeStatus);
            if (e2eeStatus.pausesSync()) {
                result.paused = true;
                result.status = QStringLiteral("paused");
                result.failedItems = static_cast<int>(store([](TaskStore &s) { return s.failedQueue().size(); }));
                return result;
            }
            if (e2eeStatus.kind == E2eeStateKind::Active) {
                const QString vaultUuid = e2eeStatus.vault.value(QStringLiteral("vault_uuid")).toString();
                const int vaultVersion = e2eeStatus.vault.value(QStringLiteral("vault_version")).toInt(1);
                const int keyVersion = e2eeStatus.vault.value(QStringLiteral("key_version")).toInt(1);
                if (!pin || pin->vaultVersion != vaultVersion || pin->keyVersion != keyVersion) {
                    write([&](TaskStore &s) {
                        E2eeStateEvaluator::savePin(s, E2eePin{owner, vaultUuid, vaultVersion, keyVersion});
                    });
                }
                activeE2ee = ActiveE2ee{storedKey->dekBytes(), keyVersion};
            }
        }

        const ActiveE2ee *e2eePtr = activeE2ee ? &*activeE2ee : nullptr;
        const PullOutcome pulled = pull(owner, e2eePtr);
        result.pulled = pulled.pulled;
        result.conflicts = pulled.conflicts;
        // A failure in this step, but for a session that ended, is no
        // reason to hold every upload back.
        try {
            result.pulled += resurrectOnSight(owner, e2eePtr);
        } catch (const StaleSyncSession &) {
            throw;
        } catch (const IdentityMismatch &) {
            throw;
        } catch (const Unauthorized &) {
            throw;
        } catch (const E2eeCryptoError &) {
            throw;
        } catch (const SyncError &) {
        }
        push(owner, e2eePtr, result.pushed, pushFailures);
        reconcileDeletions(owner, e2eePtr);
        // The one full pull is spent only by a run that finished: a token
        // the server refuses lists as an empty account, and that run does
        // not get this far.
        if (pulled.stampsContract) {
            fence(owner);
            write([](TaskStore &s) { s.setPullContractVersion(pullContractVersion); });
        }
    } catch (const NotSignedIn &failure) {
        result.error = QString::fromStdString(failure.what());
        result.notSignedIn = true;
    } catch (const Unauthorized &failure) {
        result.error = QString::fromStdString(failure.what());
        result.notSignedIn = result.sessionRefused = failure.endsSession();
        if (failure.endsSession() && m_e2ee && m_e2ee->keyStore) {
            // Wipe DEK on 401 while preserving TOFU pin (plan §4.2).
            m_e2ee->keyStore->clear();
        }
    } catch (const NetworkError &failure) {
        result.error = QString::fromStdString(failure.what());
        result.offline = true;
    } catch (const E2eeCryptoError &failure) {
        result.error = QString::fromStdString(failure.what());
    } catch (const SyncError &failure) {
        result.error = QString::fromStdString(failure.what());
    }
    // The store may be out of reach by now, when the app is closing.
    try {
        finish(result, startedAt, pushFailures, triggeredByUser);
    } catch (const SyncError &failure) {
        if (result.error.isEmpty())
            result.error = QString::fromStdString(failure.what());
        result.status = QStringLiteral("error");
    }
    return result;
}

void SyncEngine::finish(SyncResult &result, const QDateTime &startedAt, int pushFailures, bool triggeredByUser) {
    result.failedItems = static_cast<int>(store([](TaskStore &s) { return s.failedQueue().size(); }));
    result.status = !result.error.isEmpty()                       ? QStringLiteral("error")
                    : (pushFailures > 0 || result.failedItems > 0) ? QStringLiteral("partial")
                                                                   : QStringLiteral("success");
    SyncHistoryEntry entry;
    entry.timestamp = startedAt.toMSecsSinceEpoch();
    entry.status = result.status;
    entry.pushedCount = result.pushed;
    entry.pulledCount = result.pulled;
    entry.conflictsResolved = result.conflicts;
    entry.failedCount = result.failedItems;
    entry.errorMessage = result.error;
    entry.durationMs = m_clock().toMSecsSinceEpoch() - startedAt.toMSecsSinceEpoch();
    entry.triggeredBy = triggeredByUser ? QStringLiteral("user") : QStringLiteral("auto");
    const QStringList touched = m_touched;
    write([&](TaskStore &s) {
        entry.deviceId = s.deviceId();
        s.insertHistory(entry);
        if (!touched.isEmpty())
            s.announceRemote(touched);
    });
}

// Checked just before each write. A sign-out can still land between the
// check and one write, since the session is not kept in the database.
void SyncEngine::fence(const QString &owner) {
    if (m_ownerId() != owner)
        throw StaleSyncSession();
}

// Every page of a listing, or a throw: never part of one.
QList<QJsonObject> SyncEngine::listAll(SyncRemote &remote, const QString &cursor,
                                         const std::function<void(const TaskListPage &)> &onPage,
                                         bool encrypted) {
    QList<QJsonObject> all;
    QSet<QString> seen;
    int expectedTotal = -1;
    for (int page = 1;; ++page) {
        const TaskListPage result =
            encrypted ? remote.listEncryptedTasks(page, cursor) : remote.listTasks(page, cursor);
        if (result.totalItems > maxRemoteTasks)
            throw RemoteListingIncomplete(QStringLiteral("totalItems %1 exceeds cap %2").arg(result.totalItems).arg(maxRemoteTasks));
        if (result.page != page)
            throw RemoteListingIncomplete(QStringLiteral("expected page %1, got %2").arg(page).arg(result.page));
        if (expectedTotal >= 0 && result.totalItems != expectedTotal)
            throw RemoteListingIncomplete(QStringLiteral("totalItems changed mid-listing"));
        expectedTotal = result.totalItems;
        const bool isLast = result.page >= result.totalPages;
        if (result.items.isEmpty() && !isLast)
            throw RemoteListingIncomplete(QStringLiteral("empty page %1 before the last page").arg(page));
        for (const QJsonObject &wire : result.items) {
            const QString id = wire.value("task_id").toString();
            if (seen.contains(id))
                throw RemoteListingIncomplete(QStringLiteral("duplicate task_id %1").arg(id));
            seen << id;
        }
        all += result.items;
        if (all.size() > maxRemoteTasks)
            throw RemoteListingIncomplete(QStringLiteral("materialized %1 exceeds cap").arg(all.size()));
        if (onPage)
            onPage(result);
        if (isLast)
            break;
    }
    if (all.size() != expectedTotal)
        throw RemoteListingIncomplete(QStringLiteral("listed %1 of %2").arg(all.size()).arg(expectedTotal));
    return all;
}

QList<QJsonObject> SyncEngine::listAll(const QString &cursor, const std::function<void(const TaskListPage &)> &onPage,
                                       bool encrypted) {
    return listAll(m_remote, cursor, onPage, encrypted);
}

QHash<QString, SyncEngine::RemoteEntry> SyncEngine::fetchRemoteIndex(const ActiveE2ee *activeE2ee) {
    QHash<QString, RemoteEntry> index;
    for (const QJsonObject &wire : listAll(PbDates::epochCursor, {}, activeE2ee != nullptr)) {
        const QString version = wire.value("client_updated_at").toString();
        index.insert(wire.value("task_id").toString(),
                     {wire.value("id").toString(), version, PbDates::parse(version), wire.value("device_id").toString()});
    }
    return index;
}

// Whether a record for an id that is archived or deleted here may land.
// Only a remote edit strictly newer than the archiving or the delete
// brings the task back; older, equal or unreadable, the tombstone stands.
bool SyncEngine::resolveTombstone(const QString &id, const QDateTime &remoteUpdatedAt, const QDateTime &now) {
    const std::optional<qint64> at = store([&](TaskStore &s) { return s.tombstoneAtMs(id); });
    if (!at)
        return true;
    if (!remoteUpdatedAt.isValid() || !RemoteStamp::isNewer(remoteUpdatedAt, *at, now))
        return false;
    write([&](TaskStore &s) { s.removeTombstone(id); });
    m_touched << id;
    return true;
}

// A queued write (create or update) or delete, waiting or given up on.
bool SyncEngine::hasQueued(const QString &taskId, bool deletes) {
    return store([&](TaskStore &s) {
        const QList<QueueItem> rows = s.pendingQueue() + s.failedQueue();
        return std::any_of(rows.cbegin(), rows.cend(), [&](const QueueItem &item) {
            return item.taskId == taskId && (item.op == QueueItem::Op::Delete) == deletes;
        });
    });
}

SyncEngine::PullOutcome SyncEngine::pull(const QString &owner, const ActiveE2ee *activeE2ee) {
    PullOutcome outcome;
    QDateTime maxApplied;
    const QDateTime now = m_clock();
    const QString stored = store([&](TaskStore &s) {
        return activeE2ee ? s.encryptedSyncCursor() : s.syncCursor();
    });
    const int contract = store([](TaskStore &s) { return s.pullContractVersion(); });
    // An older build stored rows without a field this one reads, behind
    // its cursor: pull everything once and merge, before a push could
    // send that field empty.
    const bool backfill = contract < pullContractVersion;
    const QString cursor = backfill || stored.isEmpty() ? PbDates::epochCursor : stored;
    listAll(
        cursor,
        [&](const TaskListPage &page) {
            // Fail-closed: decrypt every record in the page before applying or advancing cursor.
            QList<QJsonObject> records;
            records.reserve(page.items.size());
            if (activeE2ee) {
                for (const QJsonObject &enc : page.items)
                    records << E2eeWireMapper::decrypt(enc, activeE2ee->dek);
            } else {
                records = page.items;
            }
            for (const QJsonObject &wire : records) {
                const QString taskId = wire.value("task_id").toString();
                const std::optional<Task> existing = store([&](TaskStore &s) { return s.task(taskId); });
                // A task that comes back over its tombstone merges into that
                // row, so what is this device's own survives.
                const std::optional<Task> buried =
                    existing ? existing : store([&](TaskStore &s) { return s.buriedTask(taskId); });
                const std::optional<Task> mapped = WireMapper::pull(wire, buried ? &*buried : nullptr);
                if (!mapped)
                    continue;
                fence(owner);
                if (!resolveTombstone(mapped->id, mapped->updatedAt, now))
                    continue;
                Task incoming = *mapped;
                incoming.updatedAt = RemoteStamp::capped(mapped->updatedAt, now);
                // A stamp from the far future does not overrule a write that
                // waits here: the push heals the record instead.
                const bool heldOff = RemoteStamp::isPastCeiling(mapped->updatedAt, now) && hasQueued(taskId, false);
                if (heldOff && !existing)
                    continue;
                MergeRow remoteRow = rowOf(incoming);
                if (heldOff)
                    remoteRow.updatedAt = existing->updatedAt.toMSecsSinceEpoch() - 1;
                const PullMerge merge =
                    pullMerge(contract, existing ? std::optional<MergeRow>(rowOf(*existing)) : std::nullopt, remoteRow);
                if (merge.action == PullAction::None)
                    continue;
                if (merge.action == PullAction::CopyFields) {
                    Task kept = *existing;
                    kept.focusDate = merge.row.focusDate;
                    kept.focusRank = merge.row.focusRank;
                    // Saved for later only when it can be: a completion or a
                    // running timer here is the newer word.
                    if (!kept.completed && !TimeTracking::runningSince(kept))
                        kept.savedAt = merge.row.savedAt;
                    fence(owner);
                    write([&](TaskStore &s) { s.upsertFromRemote(kept); });
                    m_touched << kept.id;
                    continue;
                }
                if (merge.conflict)
                    ++outcome.conflicts;
                fence(owner);
                write([&](TaskStore &s) { s.upsertFromRemote(incoming); });
                m_touched << incoming.id;
                ++outcome.pulled;
                const QDateTime stamp = PbDates::parse(wire.value("updated").toString());
                if (stamp.isValid() && (!maxApplied.isValid() || stamp > maxApplied))
                    maxApplied = stamp;
            }
        },
        activeE2ee != nullptr);
    fence(owner);
    if (maxApplied.isValid()) {
        const QString next = PbDates::cursorAfter(maxApplied);
        // A backfill never moves the cursor back.
        if (!backfill || stored.isEmpty() || next > stored) {
            write([&](TaskStore &s) {
                if (activeE2ee)
                    s.setEncryptedSyncCursor(next);
                else
                    s.setSyncCursor(next);
            });
        }
    }
    outcome.stampsContract = stored.isEmpty() || backfill;
    return outcome;
}

// Deletes made while signed out were dropped at sign-in and their ids
// remembered. The pull cannot bring those tasks back, since the tombstone
// here is newer than the server's copy. So one listing of the account,
// with the owner confirmed, brings back each remembered id it finds, and
// then forgets them.
int SyncEngine::resurrectOnSight(const QString &owner, const ActiveE2ee *activeE2ee) {
    const QStringList remembered = store([](TaskStore &s) { return s.resurrectOnSight(); });
    if (remembered.isEmpty())
        return 0;
    const QList<QJsonObject> rawListing = listAll(PbDates::epochCursor, {}, activeE2ee != nullptr);
    m_remote.confirmIdentity(owner);
    const QDateTime now = m_clock();
    int pulled = 0;
    QStringList kept;
    for (const QJsonObject &rawWire : rawListing) {
        const QString taskId = rawWire.value("task_id").toString();
        if (!remembered.contains(taskId))
            continue;
        // The archive was the last act, so it stands.
        if (store([&](TaskStore &s) { return s.isArchived(taskId); }))
            continue;
        // A delete queued since is the user's latest word.
        if (hasQueued(taskId, true)) {
            kept << taskId;
            continue;
        }
        const QJsonObject wire = activeE2ee ? E2eeWireMapper::decrypt(rawWire, activeE2ee->dek) : rawWire;
        const std::optional<Task> existing = store([&](TaskStore &s) { return s.task(taskId); });
        const std::optional<Task> buried =
            existing ? existing : store([&](TaskStore &s) { return s.buriedTask(taskId); });
        const std::optional<Task> mapped = WireMapper::pull(wire, buried ? &*buried : nullptr);
        if (!mapped)
            continue;
        if (RemoteStamp::isPastCeiling(mapped->updatedAt, now) && hasQueued(taskId, false)) {
            kept << taskId;
            continue;
        }
        Task incoming = *mapped;
        incoming.updatedAt = RemoteStamp::capped(mapped->updatedAt, now);
        if (existing && incoming.updatedAt.toMSecsSinceEpoch() <= existing->updatedAt.toMSecsSinceEpoch())
            continue;
        fence(owner);
        write([&](TaskStore &s) {
            s.removeTombstone(incoming.id);
            s.upsertFromRemote(incoming);
        });
        m_touched << incoming.id;
        ++pulled;
    }
    fence(owner);
    QStringList forgotten;
    for (const QString &id : remembered)
        if (!kept.contains(id))
            forgotten << id;
    write([&](TaskStore &s) { s.forgetResurrectOnSight(forgotten); });
    return pulled;
}

void SyncEngine::push(const QString &owner, const ActiveE2ee *activeE2ee, int &pushed, int &failures) {
    const QList<QueueItem> pending = store([](TaskStore &s) { return s.pendingQueue(); });
    // The index is for the queue. With nothing queued, reconciliation's
    // listing is the only one.
    if (pending.isEmpty())
        return;
    const QString deviceId = store([](TaskStore &s) { return s.deviceId(); });
    const int defaultReminder = store([](TaskStore &s) { return s.reminderSettings().defaultReminder; });
    QHash<QString, RemoteEntry> index = fetchRemoteIndex(activeE2ee);
    bool identityConfirmed = false;
    // The version this push wrote for a task, so that a delete of it later
    // in the same push knows the listed version as its own.
    QHash<QString, QString> writtenThisPush;
    const QDateTime now = m_clock();
    const qint64 nowMs = now.toMSecsSinceEpoch();

    for (const QueueItem &item : pending) {
        fence(owner);
        if (item.retryCount > 0) {
            const int step = std::min<int>(item.retryCount - 1, static_cast<int>(std::size(backoffMs)) - 1);
            if (nowMs < item.lastAttemptAt + backoffMs[step])
                continue;
        }
        // A refused token lists as a guest, so a task that is not listed
        // proves nothing until the server names this account. Once a push,
        // outside the item's own handling: a refusal ends the push and
        // charges no row.
        if (!index.contains(item.taskId) && !identityConfirmed) {
            m_remote.confirmIdentity(owner);
            identityConfirmed = true;
            fence(owner);
        }
        try {
            if (item.op != QueueItem::Op::Delete) {
                if (!item.payload) {
                    write([&](TaskStore &s) { s.markQueueItemDone(item.id); });
                    continue;
                }
                const Task &payload = *item.payload;
                const bool listed = index.contains(item.taskId);
                const RemoteEntry remoteEntry = index.value(item.taskId);
                // A version that is missing or unreadable may protect a
                // record; it never licenses writing over it.
                if (listed && !remoteEntry.stamp.isValid())
                    throw MalformedRemoteVersion();
                if (listed && RemoteStamp::isNewer(remoteEntry.stamp, payload.updatedAt.toMSecsSinceEpoch(), now)) {
                    // The server's copy is the newer: the pull delivers it.
                    write([&](TaskStore &s) { s.markQueueItemDone(item.id); });
                    continue;
                }
                const std::optional<Task> current = store([&](TaskStore &s) { return s.task(item.taskId); });
                if (!listed && !current) {
                    // The server lists no record and the task is no longer
                    // here: creating it from this snapshot would bring back
                    // a task the user removed.
                    write([&](TaskStore &s) { s.markQueueItemDone(item.id); });
                    continue;
                }
                // Where the task is placed comes from the row as it is now.
                Task sending = payload;
                if (current) {
                    sending.savedAt = current->savedAt;
                    sending.focusDate = current->focusDate;
                    sending.focusRank = current->focusRank;
                }
                const int offset = current && current->notifyBefore ? *current->notifyBefore : defaultReminder;
                QJsonObject wire = WireMapper::push(sending, deviceId, owner, offset, current.has_value());
                if (listed) {
                    // Compute +1ms CAS bump BEFORE encrypting so AAD matches wire column.
                    const QString outgoing = wire.value("client_updated_at").toString();
                    const QString sent = RemoteStamp::guardedVersion(outgoing, remoteEntry.version);
                    wire["client_updated_at"] = sent;
                    if (activeE2ee) {
                        const QJsonObject enc = E2eeWireMapper::encrypt(wire, activeE2ee->dek, activeE2ee->keyVersion);
                        m_remote.updateEncryptedTaskGuarded(remoteEntry.recordId, remoteEntry.version, enc);
                    } else {
                        m_remote.updateTaskGuarded(remoteEntry.recordId, remoteEntry.version, wire);
                    }
                    index.insert(item.taskId, {remoteEntry.recordId, sent, PbDates::parse(sent), deviceId});
                    writtenThisPush.insert(item.taskId, sent);
                    if (sent != outgoing) {
                        // The server holds the bumped stamp, so the row
                        // takes it too: an archive queued next carries the
                        // row's stamp, and a stale one would read as a
                        // newer edit from elsewhere.
                        fence(owner);
                        write([&](TaskStore &s) {
                            s.restampIfUnchanged(item.taskId, payload.updatedAt.toMSecsSinceEpoch(),
                                                 PbDates::parse(sent).toMSecsSinceEpoch());
                        });
                    }
                } else {
                    const QJsonObject created =
                        activeE2ee ? m_remote.createEncryptedTask(
                                         E2eeWireMapper::encrypt(wire, activeE2ee->dek, activeE2ee->keyVersion))
                                   : m_remote.createTask(wire);
                    const QString version = created.value("client_updated_at").toString();
                    index.insert(item.taskId, {created.value("id").toString(), version, PbDates::parse(version),
                                               created.value("device_id").toString()});
                    writtenThisPush.insert(item.taskId, version);
                }
                write([&](TaskStore &s) { s.markQueueItemDone(item.id); });
                ++pushed;
            } else {
                const bool listed = index.contains(item.taskId);
                const RemoteEntry entry = index.value(item.taskId);
                // This device's own write: the version this push wrote, or
                // its own one-millisecond bump from an earlier push.
                const bool ownBump = listed && item.payload && entry.deviceId == deviceId && entry.stamp.isValid()
                                     && entry.stamp.toMSecsSinceEpoch() == item.payload->updatedAt.toMSecsSinceEpoch() + 1;
                const bool ownWrite = listed && (writtenThisPush.value(item.taskId) == entry.version || ownBump);
                // An archive's delete carries the task as archived: a
                // server copy newer than that was edited elsewhere since,
                // and stays. Any delete is stale once the server's copy
                // changed after it was queued.
                const bool afterArchive = entry.stamp.isValid() && item.payload
                                          && RemoteStamp::isNewer(entry.stamp, item.payload->updatedAt.toMSecsSinceEpoch(), now);
                const bool afterQueued = entry.stamp.isValid() && RemoteStamp::isNewer(entry.stamp, item.timestamp, now);
                if ((!ownWrite && afterArchive) || afterQueued) {
                    write([&](TaskStore &s) { s.markQueueItemDone(item.id); });
                    continue;
                }
                if (listed) {
                    if (activeE2ee)
                        m_remote.deleteEncryptedTaskGuarded(entry.recordId, entry.version);
                    else
                        m_remote.deleteTaskGuarded(entry.recordId, entry.version);
                }
                index.remove(item.taskId);
                write([&](TaskStore &s) { s.markQueueItemDone(item.id); });
                ++pushed;
            }
            if (m_throttleMs > 0)
                QThread::msleep(static_cast<unsigned long>(m_throttleMs));
        } catch (const RateLimited &) {
            return; // what waits goes on waiting for the next run
        } catch (const VaultConflict &) {
            return; // vault migrated or rotated concurrently; stay pending without spending retries
        } catch (const VersionConflict &) {
            continue; // another device wrote since the listing: not charged, and the next run decides
        } catch (const StaleSyncSession &) {
            throw;
        } catch (const Unauthorized &) {
            throw; // ends the push and charges no row
        } catch (const SyncError &failure) {
            const bool nowFailed = item.retryCount + 1 >= 5;
            if (nowFailed)
                ++failures;
            const QString error = QString::fromStdString(failure.what());
            write([&](TaskStore &s) { s.bumpQueueRetry(item.id, error, nowMs, nowFailed); });
        }
    }
}

// Destructive, and last. A task that is here and not on the server: with
// a change that waits, it is kept (the push is still trying); with only a
// change that was given up on, its content never reached the server, so
// it goes to the trash, where it can be had back; with neither, the delete
// came from another device and is applied here. A guest's listing is empty
// too, so nothing is removed until the server confirms the owner.
void SyncEngine::reconcileDeletions(const QString &owner, const ActiveE2ee *activeE2ee) {
    const QSet<QString> remoteIds = [&] {
        const QHash<QString, RemoteEntry> index = fetchRemoteIndex(activeE2ee);
        return QSet<QString>(index.keyBegin(), index.keyEnd());
    }();
    // Tasks before queues: a task and its queue row are written together,
    // so a task in this snapshot has its row in the reads below.
    const QList<Task> active = store([](TaskStore &s) { return s.tasks(); });
    auto ids = [](const QList<QueueItem> &rows) {
        QSet<QString> found;
        for (const QueueItem &row : rows)
            found << row.taskId;
        return found;
    };
    const QSet<QString> pending = ids(store([](TaskStore &s) { return s.pendingQueue(); }));
    const QSet<QString> failed = ids(store([](TaskStore &s) { return s.failedQueue(); }));
    const qint64 nowMs = m_clock().toMSecsSinceEpoch();
    QList<Task> unprotected;
    for (const Task &task : active)
        if (!remoteIds.contains(task.id) && !pending.contains(task.id))
            unprotected << task;
    if (unprotected.isEmpty())
        return;
    m_remote.confirmIdentity(owner);
    // That waited on the network: a change queued meanwhile protects its task.
    const QSet<QString> queuedSince = ids(store([](TaskStore &s) { return s.pendingQueue(); }));
    for (const Task &task : unprotected) {
        if (queuedSince.contains(task.id))
            continue;
        fence(owner);
        const bool abandon = failed.contains(task.id);
        const bool gone = store([&](TaskStore &s) {
            return abandon ? s.abandonToTrash(task.id, nowMs) : s.deleteFromRemote(task.id);
        });
        if (gone)
            m_touched << task.id;
    }
}
