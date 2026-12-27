#pragma once
#include <stdint.h>

// Gregorian civil dates for unsigned Unix seconds. Independent of the RTC's
// two-digit year, the local timezone and libc's normalization of invalid dates.
namespace Civil {
struct Date { int year, month, day; };

inline int monthLength(int year, int month){
    if(month < 1 || month > 12) return 0;
    if(month == 2) return 28 + (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    return (month == 4 || month == 6 || month == 9 || month == 11) ? 30 : 31;
}

// Howard Hinnant's civil_from_days and days_from_civil. Start each year
// in March so the leap day comes last. Days are relative to 1970-01-01.
inline Date fromDays(uint32_t days){
    uint32_t z = days + 719468u;
    uint32_t era = z / 146097u;
    uint32_t doe = z - era * 146097u;
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    uint32_t y = yoe + era * 400u;
    uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint32_t mp = (5u * doy + 2u) / 153u;
    uint32_t d = doy - (153u * mp + 2u) / 5u + 1u;
    uint32_t m = mp < 10u ? mp + 3u : mp - 9u;
    y += (m <= 2u);
    return {int(y), int(m), int(d)};
}

// Zero is the existing invalid-date sentinel for the conversion helpers.
inline uint32_t epoch(int year, int month, int day, int hour, int minute, int second){
    if(year < 1970 || year > 2106 || day < 1 || day > monthLength(year, month) ||
       hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return 0;
    year -= month <= 2;
    unsigned y = year % 400;
    unsigned mp = month > 2 ? month - 3 : month + 9;
    unsigned days = (year / 400) * 146097u + y * 365 + y / 4 - y / 100 +
                    (153 * mp + 2) / 5 + day - 1 - 719468u;
    uint64_t seconds = uint64_t(days) * 86400 + hour * 3600 + minute * 60 + second;
    return seconds <= UINT32_MAX ? uint32_t(seconds) : 0;
}
} // namespace Civil
