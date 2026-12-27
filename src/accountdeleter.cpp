#include "accountdeleter.h"

#include "syncengine.h"
#include "wire.h"

#include <QJsonObject>
#include <QThread>

namespace {

DeleteAccountOutcome failureFor(bool erasedAny, bool authFailure) {
    if (authFailure)
        return erasedAny ? DeleteAccountOutcome::PartialAuthRejected : DeleteAccountOutcome::SessionExpired;
    return erasedAny ? DeleteAccountOutcome::PartialRetry : DeleteAccountOutcome::Failed;
}

} // namespace

DeleteAccountOutcome AccountDeleter::run(SyncRemote &remote, const QString &ownerId, int throttleMs) {
    if (ownerId.isEmpty())
        return DeleteAccountOutcome::SessionExpired;

    try {
        remote.deleteAccountViaRoute();
        return DeleteAccountOutcome::Deleted;
    } catch (const Unauthorized &) {
        return DeleteAccountOutcome::SessionExpired;
    } catch (const HttpError &err) {
        if (err.code != 404)
            return DeleteAccountOutcome::Failed;
    } catch (const SyncError &) {
        return DeleteAccountOutcome::Failed;
    }

    bool erasedAny = false;
    for (int pass = 0; pass < maxPasses; ++pass) {
        try {
            const QList<QJsonObject> records = SyncEngine::listAll(remote, PbDates::epochCursor);
            QStringList recordIds;
            recordIds.reserve(records.size());
            for (const QJsonObject &record : records) {
                const QString recordId = record.value("id").toString();
                if (recordId.isEmpty())
                    throw RemoteListingIncomplete(QStringLiteral("Remote task record id is missing"));
                recordIds << recordId;
            }
            if (recordIds.isEmpty()) {
                // A refused token lists as an empty account; confirm identity
                // before trusting the empty listing and deleting the user.
                remote.confirmIdentity(ownerId);
                remote.deleteUserRecord(ownerId);
                return DeleteAccountOutcome::Deleted;
            }
            for (const QString &recordId : recordIds) {
                remote.deleteTaskDirect(recordId);
                erasedAny = true;
                if (throttleMs > 0)
                    QThread::msleep(static_cast<unsigned long>(throttleMs));
            }
        } catch (const Unauthorized &) {
            return failureFor(erasedAny, true);
        } catch (const IdentityMismatch &) {
            return failureFor(erasedAny, true);
        } catch (const SyncError &) {
            return failureFor(erasedAny, false);
        }
    }
    return failureFor(erasedAny, false);
}
