#include "state/IsoTime.hpp"

#include <cstdio>

namespace {

// Days since 1970-01-01 to a civil date.
void getCivilDate(long long daysSinceEpoch, long long& year, unsigned& month, unsigned& day) {
    const long long shifted = daysSinceEpoch + 719468;
    const long long era = (shifted >= 0 ? shifted : shifted - 146096) / 146097;
    const unsigned dayOfEra = static_cast<unsigned>(shifted - era * 146097);
    const unsigned yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const unsigned dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const unsigned monthIndex = (5 * dayOfYear + 2) / 153;
    day = dayOfYear - (153 * monthIndex + 2) / 5 + 1;
    month = monthIndex < 10 ? monthIndex + 3 : monthIndex - 9;
    year = static_cast<long long>(yearOfEra) + era * 400 + (month <= 2 ? 1 : 0);
}

} // namespace

std::string formatIsoUtc(StateTime time) {
    const long long totalSeconds = std::chrono::duration_cast<std::chrono::seconds>(time.time_since_epoch()).count();
    long long days = totalSeconds / 86400;
    long long secondOfDay = totalSeconds % 86400;
    if (secondOfDay < 0) {
        secondOfDay += 86400;
        --days;
    }
    long long year = 0;
    unsigned month = 0;
    unsigned day = 0;
    getCivilDate(days, year, month, day);
    char text[32];
    std::snprintf(text, sizeof(text), "%04lld-%02u-%02uT%02lld:%02lld:%02lldZ", year, month, day, secondOfDay / 3600,
                  secondOfDay % 3600 / 60, secondOfDay % 60);
    return text;
}
