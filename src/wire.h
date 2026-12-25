#pragma once

#include "task.h"

#include <QDateTime>
#include <QJsonObject>
#include <QString>
#include <optional>

// The server's dates. Reading is lenient: a space or a T between the date
// and the time, with or without a fraction, a Z or an offset. Writing is
// always UTC with milliseconds, a T and a Z; the pull cursor alone uses the
// server's own form, with a space.
namespace PbDates {

QDateTime parse(const QString &raw);
QString formatWire(const QDateTime &date); // "" for no date
QString formatSpace(const QDateTime &date);
// Where the next pull starts: five seconds before the last record that
// was applied, to catch a write that landed at the boundary.
QString cursorAfter(const QDateTime &maxApplied);
inline const QString epochCursor = QStringLiteral("1970-01-01 00:00:00.000Z");

} // namespace PbDates

// A record's stamp comes from the clock of the device that wrote it, so
// one far in the future must not win for ever. Past now plus five minutes
// it is not trusted.
namespace RemoteStamp {

bool isPastCeiling(const QDateTime &remote, const QDateTime &now);
// The stamp as it is taken in: compared and stored at the ceiling at most.
QDateTime capped(const QDateTime &remote, const QDateTime &now);
// Whether a remote may overrule a queued write or a tombstone. A stamp
// from the far future is never newer.
bool isNewer(const QDateTime &remote, qint64 thanMs, const QDateTime &now);
// The guarded route refuses a write whose stamp equals the stored one, so
// such a write sends one millisecond more. Compared as text: only the very
// same text is bumped.
QString guardedVersion(const QString &outgoing, const QString &expected);

} // namespace RemoteStamp

// A task as the server's `tasks` collection holds it, and back. The names
// are the server's, and no other field may be added or renamed.
namespace WireMapper {

// With `hasCurrentRow` false the record leaves out where the task is
// placed (saved for later, the top three), so the server keeps its own.
QJsonObject push(const Task &task, const QString &deviceId, const QString &owner, int defaultReminder,
                 bool hasCurrentRow = true);

// Nothing when the record cannot be used. With this device's copy given,
// the server wins what is synced, and the device keeps what is its own:
// the parent link, its reminder state (but when the due date moved), and
// its time entries, which the wire holds only in a lossy form.
std::optional<Task> pull(const QJsonObject &wire, const Task *local);

} // namespace WireMapper
