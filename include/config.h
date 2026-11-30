#pragma once

#include <cstdint>
#include <optional>

struct MonitorSettings {
    double pulsesPerLiter = 330.0;  // UNCALIBRATED: verify against the meter.
    std::optional<double> frequencyOffsetHz;
    std::uint32_t minimumPulseWidthMicros = 0;
    std::uint32_t sampleIntervalSeconds = 10;
    int localUtcOffsetMinutes = 0;
    double leakMinFlowLitersPerMinute = 0.5;  // UNVERIFIED starting threshold.
    double leakContinuousHours = 2.0;
    double leakMaxGapMinutes = 5.0;  // UNVERIFIED starting gap allowance.

    void validate() const;
};

namespace HardwarePins {
constexpr int kFlowSensorPin = -1;  // UNCONFIRMED - check board silkscreen.
constexpr int kSdClockPin = -1;     // UNCONFIRMED - check board silkscreen.
constexpr int kSdMisoPin = -1;      // UNCONFIRMED - check board silkscreen.
constexpr int kSdMosiPin = -1;     // UNCONFIRMED - check board silkscreen.
constexpr int kSdChipSelectPin = -1;  // UNCONFIRMED - check board silkscreen.
}  // namespace HardwarePins
