#pragma once

#include <cstddef>

inline constexpr char kWaterCsvHeader[] =
    "timestamp,flow_rate_l_per_min,total_volume_l,daily_volume_l,"
    "daily_change_l,pulse_count,uptime_seconds,wifi_connected,"
    "sensor_error,storage_error,boot_count,leak_event";

inline constexpr std::size_t kMaxDailyCsvBytes = 32U * 1024U * 1024U;
inline constexpr std::size_t kMaxCsvRecordBytes = 4096U;
