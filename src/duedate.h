#pragma once

#include <QDate>
#include <QDateTime>
#include <QString>
#include <QTime>
#include <QTimeZone>
#include <optional>

// A due date is one instant, as every GSD client stores it. Whether it has a
// time of day is read from it: local midnight is "all day", which is all the
// web and iOS write, and any other time is a time of day. These are the rules
// of the shared due-time corpus, which the tests run case by case.
namespace DueTime {

// The local date and time for a zone, the way the other clients resolve a
// wall-clock time that a daylight-saving change skips or repeats: a time
// inside a gap moves forward by the gap, and one that happens twice takes
// the first.
QDateTime at(const QDate &date, const QTime &time, const QTimeZone &zone);
// The very last millisecond of that local date, for an inclusive range end.
QDateTime endOfDay(const QDate &date, const QTimeZone &zone);

QDate dateOf(const QDateTime &due, const QTimeZone &zone);
// Nothing for an all-day due date.
std::optional<QTime> timeOf(const QDateTime &due, const QTimeZone &zone);

// Moves the due date to another day and keeps the time of day already set,
// to the millisecond. With no due date yet it starts all day.
QDateTime onDate(const QDateTime &due, const QDate &date, const QTimeZone &zone);
// Sets the time of day on the same local date, to the minute. No time makes
// it all day again.
QDateTime atTime(const QDateTime &due, const std::optional<QTime> &time, const QTimeZone &zone);

} // namespace DueTime

// The quick choices beside the date field, resolved against the local day.
namespace DuePreset {

QDate today(const QDate &today);
// The Friday of this week; on a weekend, the Friday after.
QDate thisWeek(const QDate &today);
// The Monday strictly after today.
QDate nextWeek(const QDate &today);

} // namespace DuePreset
