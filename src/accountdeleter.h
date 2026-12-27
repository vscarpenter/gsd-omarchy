#pragma once

#include "syncports.h"

#include <QMetaType>
#include <QString>

// What an account-deletion attempt did on the server. The caller touches no
// local tasks until the outcome is Deleted; when any remote task was erased
// before a failure, the local session must still end so the next sync does
// not read the server's absence as a delete from another device.
enum class DeleteAccountOutcome {
    Deleted,
    SessionExpired,
    PartialAuthRejected,
    PartialRetry,
    Failed
};

Q_DECLARE_METATYPE(DeleteAccountOutcome)

// Route-first account erasure with a bounded client-side fallback. Only HTTP
// 404 from DELETE /api/gsd/account falls back to enumerating and deleting
// remote task records, confirming identity, and then deleting the user
// record once a complete listing comes back empty.
class AccountDeleter {
public:
    static constexpr int maxPasses = 3;

    static DeleteAccountOutcome run(SyncRemote &remote, const QString &ownerId, int throttleMs = 100);
};
