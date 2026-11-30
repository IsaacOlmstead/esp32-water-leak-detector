#include "flow_monitor.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {
constexpr std::int64_t kSecondsPerDay = 86400;
constexpr std::int64_t kUnixEpochDayOffset = 719468;

std::int64_t floorDivide(std::int64_t value, std::int64_t divisor) {
    const std::int64_t quotient = value / divisor;
    const std::int64_t remainder = value % divisor;
    return remainder < 0 ? quotient - 1 : quotient;
}

std::int64_t daysFromCivil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
    const int adjustedMonth = static_cast<int>(month) + (month > 2 ? -3 : 9);
    const unsigned dayOfYear =
        static_cast<unsigned>((153 * adjustedMonth + 2) / 5) + day - 1;
    const unsigned dayOfEra =
        yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return static_cast<std::int64_t>(era) * 146097 +
           static_cast<std::int64_t>(dayOfEra) - kUnixEpochDayOffset;
}

struct CivilDate {
    int year;
    unsigned month;
    unsigned day;
};

CivilDate civilFromDays(std::int64_t days) {
    days += kUnixEpochDayOffset;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned dayOfEra =
        static_cast<unsigned>(days - era * 146097);
    const unsigned yearOfEra =
        (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 -
         dayOfEra / 146096) /
        365;
    int year = static_cast<int>(yearOfEra) + static_cast<int>(era * 400);
    const unsigned dayOfYear =
        dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const unsigned monthPrime = (5 * dayOfYear + 2) / 153;
    const unsigned day =
        dayOfYear - (153 * monthPrime + 2) / 5 + 1;
    const unsigned month =
        static_cast<unsigned>(static_cast<int>(monthPrime) +
                              (monthPrime < 10 ? 3 : -9));
    year += month <= 2;
    return {year, month, day};
}

bool isLeapYear(int year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

unsigned daysInMonth(int year, unsigned month) {
    constexpr unsigned kMonthDays[] = {31, 28, 31, 30, 31, 30,
                                        31, 31, 30, 31, 30, 31};
    return month == 2 && isLeapYear(year) ? 29 : kMonthDays[month - 1];
}

std::string formatDate(int year, unsigned month, unsigned day) {
    char buffer[11];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", year, month, day);
    return buffer;
}

void validateTimezoneOffset(int offsetMinutes) {
    if (offsetMinutes < -14 * 60 || offsetMinutes > 14 * 60) {
        throw std::invalid_argument("timezone offset must be within +/-14 hours");
    }
}
}  // namespace

FlowMonitor::FlowMonitor(MonitorSettings settings, PersistedState initialState)
    : settings_(std::move(settings)), state_(std::move(initialState)) {
    settings_.validate();
    if (!std::isfinite(state_.totalVolumeLiters) ||
        !std::isfinite(state_.dailyVolumeLiters) ||
        state_.totalVolumeLiters < 0.0 || state_.dailyVolumeLiters < 0.0) {
        throw std::invalid_argument(
            "persisted volumes must be finite and non-negative");
    }
}

Measurement FlowMonitor::recordSample(
    std::uint64_t pulseCount,
    std::uint32_t intervalSeconds,
    std::optional<std::int64_t> endTimeUtc,
    std::uint64_t uptimeSeconds,
    bool wifiConnected,
    std::string sensorError) {
    if (intervalSeconds == 0) {
        throw std::invalid_argument("sample interval must be greater than zero");
    }
    const double correctedPulses =
        static_cast<double>(pulseCount) +
        settings_.frequencyOffsetHz.value_or(0.0) * intervalSeconds;
    const double sampleVolume = correctedPulses / settings_.pulsesPerLiter;
    state_.totalVolumeLiters += sampleVolume;
    double dailyChange = sampleVolume;
    std::string dateForRecord;

    if (endTimeUtc.has_value()) {
        const std::string endDate =
            localDateKey(*endTimeUtc, settings_.localUtcOffsetMinutes);
        if (state_.localDate != endDate) {
            state_.localDate = endDate;
            state_.dailyVolumeLiters = 0.0;
        }
        state_.dailyVolumeLiters += sampleVolume;
        dateForRecord = endDate;
    } else {
        state_.dailyVolumeLiters += sampleVolume;
        dateForRecord = state_.localDate;
    }

    Measurement measurement;
    measurement.timestamp = endTimeUtc.has_value()
                               ? formatIso8601Local(*endTimeUtc,
                                                    settings_.localUtcOffsetMinutes)
                               : "unavailable";
    measurement.localDate = std::move(dateForRecord);
    measurement.pulseCount = pulseCount;
    measurement.uptimeSeconds = uptimeSeconds;
    measurement.flowRateLitersPerMinute =
        sampleVolume * 60.0 / static_cast<double>(intervalSeconds);
    measurement.totalVolumeLiters = state_.totalVolumeLiters;
    measurement.dailyVolumeLiters = state_.dailyVolumeLiters;
    measurement.dailyChangeLiters = dailyChange;
    measurement.clockAvailable = endTimeUtc.has_value();
    measurement.wifiConnected = wifiConnected;
    measurement.sensorError = std::move(sensorError);
    return measurement;
}

const PersistedState& FlowMonitor::state() const {
    return state_;
}

std::optional<std::int64_t> parseIso8601Utc(const std::string& value) {
    if (value.size() != 20 || value[4] != '-' || value[7] != '-' ||
        value[10] != 'T' || value[13] != ':' || value[16] != ':' ||
        value[19] != 'Z') {
        throw std::invalid_argument("timestamp must use YYYY-MM-DDTHH:MM:SSZ");
    }

    auto digits = [&value](std::size_t start, std::size_t count) {
        int result = 0;
        for (std::size_t i = start; i < start + count; ++i) {
            if (value[i] < '0' || value[i] > '9') {
                throw std::invalid_argument("timestamp contains a non-digit");
            }
            result = result * 10 + value[i] - '0';
        }
        return result;
    };

    const int year = digits(0, 4);
    const unsigned month = static_cast<unsigned>(digits(5, 2));
    const unsigned day = static_cast<unsigned>(digits(8, 2));
    const int hour = digits(11, 2);
    const int minute = digits(14, 2);
    const int second = digits(17, 2);
    if (month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month) ||
        hour > 23 || minute > 59 || second > 59) {
        throw std::invalid_argument("timestamp contains an invalid date or time");
    }

    return daysFromCivil(year, month, day) * kSecondsPerDay + hour * 3600 +
           minute * 60 + second;
}

std::string formatIso8601Local(std::int64_t timeUtc, int timezoneOffsetMinutes) {
    validateTimezoneOffset(timezoneOffsetMinutes);
    const std::int64_t localTime =
        timeUtc + static_cast<std::int64_t>(timezoneOffsetMinutes) * 60;
    const std::int64_t dayNumber = floorDivide(localTime, kSecondsPerDay);
    const std::int64_t secondsOfDay = localTime - dayNumber * kSecondsPerDay;
    const CivilDate date = civilFromDays(dayNumber);
    const int hour = static_cast<int>(secondsOfDay / 3600);
    const int minute = static_cast<int>((secondsOfDay % 3600) / 60);
    const int second = static_cast<int>(secondsOfDay % 60);
    const int absoluteOffset = std::abs(timezoneOffsetMinutes);
    std::ostringstream result;
    result << std::setfill('0') << std::setw(4) << date.year << '-'
           << std::setw(2) << date.month << '-' << std::setw(2) << date.day
           << 'T' << std::setw(2) << hour << ':' << std::setw(2) << minute
           << ':' << std::setw(2) << second
           << (timezoneOffsetMinutes < 0 ? '-' : '+') << std::setw(2)
           << absoluteOffset / 60 << ':' << std::setw(2) << absoluteOffset % 60;
    return result.str();
}

std::string localDateKey(std::int64_t timeUtc, int timezoneOffsetMinutes) {
    validateTimezoneOffset(timezoneOffsetMinutes);
    const std::int64_t localTime =
        timeUtc + static_cast<std::int64_t>(timezoneOffsetMinutes) * 60;
    const CivilDate date = civilFromDays(floorDivide(localTime, kSecondsPerDay));
    return formatDate(date.year, date.month, date.day);
}
