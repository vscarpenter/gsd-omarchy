#include "duedate.h"

namespace DueTime {

QDateTime at(const QDate &date, const QTime &time, const QTimeZone &zone) {
    return QDateTime(date, time, zone, QDateTime::TransitionResolution::RelativeToBefore).toUTC();
}

QDateTime endOfDay(const QDate &date, const QTimeZone &zone) {
    return QDateTime(date, QTime(23, 59, 59, 999), zone, QDateTime::TransitionResolution::RelativeToBefore).toUTC();
}

QDate dateOf(const QDateTime &due, const QTimeZone &zone) {
    return due.toTimeZone(zone).date();
}

std::optional<QTime> timeOf(const QDateTime &due, const QTimeZone &zone) {
    const QTime time = due.toTimeZone(zone).time();
    if (time == QTime(0, 0))
        return std::nullopt;
    return time;
}

QDateTime onDate(const QDateTime &due, const QDate &date, const QTimeZone &zone) {
    // The wall clock as it reads, so a day with no midnight keeps its 01:00.
    const QTime time = due.isValid() ? due.toTimeZone(zone).time() : QTime(0, 0);
    return at(date, time, zone);
}

QDateTime atTime(const QDateTime &due, const std::optional<QTime> &time, const QTimeZone &zone) {
    const QTime clock = time ? QTime(time->hour(), time->minute()) : QTime(0, 0);
    return at(dateOf(due, zone), clock, zone);
}

} // namespace DueTime

namespace DuePreset {

QDate today(const QDate &today) {
    return today;
}

QDate thisWeek(const QDate &today) {
    // Monday is 1 and Friday is 5; a weekend looks to the week ahead.
    const int day = today.dayOfWeek();
    return today.addDays(day <= 5 ? 5 - day : 12 - day);
}

QDate nextWeek(const QDate &today) {
    return today.addDays(8 - today.dayOfWeek());
}

} // namespace DuePreset
