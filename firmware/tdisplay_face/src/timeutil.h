// timeutil.h -- local date and time from a plain number of seconds.
//
// The keychain keeps time as "local seconds": seconds since 1970-01-01 00:00 in
// the wall-clock time of wherever you are (the iPhone sends local time, so there's
// no time zone math to do). These helpers turn that number into a date and back.
// The day math is Howard Hinnant's well-known days_from_civil / civil_from_days.

#pragma once

#include <stdint.h>

struct LocalTime {
  int year, month, day;      // month 1..12, day 1..31
  int hour, minute, second;
  int weekday;               // 0 = Sunday ... 6 = Saturday
};

// Days since 1970-01-01 for a calendar date.
inline int64_t daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  int64_t yoe = y - era * 400;                                   // year of era, 0..399
  int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;  // day of year, 0..365
  int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;           // day of era
  return era * 146097 + doe - 719468;
}

// The calendar date of a day number (the reverse of daysFromCivil).
inline void civilFromDays(int64_t z, int& y, int& m, int& d) {
  z += 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  int64_t doe = z - era * 146097;
  int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int64_t mp = (5 * doy + 2) / 153;
  d = (int)(doy - (153 * mp + 2) / 5 + 1);
  m = (int)(mp < 10 ? mp + 3 : mp - 9);
  y = (int)(yoe + era * 400 + (m <= 2));
}

inline int64_t makeLocal(int year, int month, int day, int hour, int minute, int second) {
  return daysFromCivil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second;
}

inline LocalTime breakDown(int64_t local) {
  int64_t days = local >= 0 ? local / 86400 : (local - 86399) / 86400;
  int64_t secs = local - days * 86400;
  LocalTime t;
  civilFromDays(days, t.year, t.month, t.day);
  t.hour = (int)(secs / 3600);
  t.minute = (int)(secs / 60 % 60);
  t.second = (int)(secs % 60);
  t.weekday = (int)((days % 7 + 11) % 7);   // 1970-01-01 was a Thursday (4)
  return t;
}
