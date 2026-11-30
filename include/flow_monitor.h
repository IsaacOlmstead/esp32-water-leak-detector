#pragma once

#include "config.h"

#include <cstdint>
#include <optional>
#include <string>

struct PersistedState {
    double totalVolumeLiters = 0.0;
    double dailyVolumeLiters = 0.0;
    std::string localDate;
    std::uint64_t bootCount = 0;
};

struct Measurement {
    std::string timestamp;
    std::string localDate;
    std::uint64_t pulseCount = 0;
    std::uint64_t uptimeSeconds = 0;
    double flowRateLitersPerMinute = 0.0;
    double totalVolumeLiters = 0.0;
    double dailyVolumeLiters = 0.0;
    double dailyChangeLiters = 0.0;
    bool clockAvailable = false;
    bool wifiConnected = false;
    std::string sensorError;
    std::string storageError;
    std::uint64_t bootCount = 0;
    std::string leakEvent;
};

class FlowMonitor {
public:
    FlowMonitor(MonitorSettings settings, PersistedState initialState = {});

    Measurement recordSample(
        std::uint64_t pulseCount,
        std::uint32_t intervalSeconds,
        std::optional<std::int64_t> endTimeUtc,
        std::uint64_t uptimeSeconds,
        bool wifiConnected,
        std::string sensorError = {});

    const PersistedState& state() const;

private:
    MonitorSettings settings_;
    PersistedState state_;
};

std::optional<std::int64_t> parseIso8601Utc(const std::string& value);
std::string formatIso8601Local(std::int64_t timeUtc, int timezoneOffsetMinutes);
std::string localDateKey(std::int64_t timeUtc, int timezoneOffsetMinutes);
