#include "config.h"

#include <cmath>
#include <stdexcept>

void MonitorSettings::validate() const {
    if (!std::isfinite(pulsesPerLiter) || pulsesPerLiter <= 0.0) {
        throw std::invalid_argument("pulses_per_liter must be positive");
    }
    if (frequencyOffsetHz.has_value() &&
        (!std::isfinite(*frequencyOffsetHz) || *frequencyOffsetHz < 0.0)) {
        throw std::invalid_argument(
            "frequency_offset_hz must be finite and non-negative");
    }
    if (minimumPulseWidthMicros > 1000000) {
        throw std::invalid_argument(
            "minimum_pulse_width_us must not exceed 1000000");
    }
    if (sampleIntervalSeconds == 0 || sampleIntervalSeconds > 86400) {
        throw std::invalid_argument(
            "sample_interval_seconds must be between 1 and 86400");
    }
    if (localUtcOffsetMinutes < -14 * 60 ||
        localUtcOffsetMinutes > 14 * 60) {
        throw std::invalid_argument(
            "local_utc_offset_minutes must be within +/-14 hours");
    }
    if (!std::isfinite(leakMinFlowLitersPerMinute) ||
        leakMinFlowLitersPerMinute < 0.0) {
        throw std::invalid_argument("leak_min_flow_lpm must be non-negative");
    }
    if (!std::isfinite(leakContinuousHours) || leakContinuousHours <= 0.0) {
        throw std::invalid_argument("leak_continuous_hours must be positive");
    }
    if (!std::isfinite(leakMaxGapMinutes) || leakMaxGapMinutes < 0.0) {
        throw std::invalid_argument("leak_max_gap_minutes must be non-negative");
    }
}
