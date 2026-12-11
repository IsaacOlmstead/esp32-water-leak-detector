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
constexpr int kFlowSensorPin = 10;  // UNVERIFIED: GPIO interrupt input.
constexpr int kPressureAdcPin = 1;  // GPIO1 / A1: ADC1 input.
constexpr int kSdClockPin = 4;      // UNVERIFIED: SPI SCK.
constexpr int kSdMisoPin = 5;       // UNVERIFIED: SPI MISO.
constexpr int kSdMosiPin = 6;       // UNVERIFIED: SPI MOSI.
constexpr int kSdChipSelectPin = 7; // UNVERIFIED: SPI CS.
}  // namespace HardwarePins

namespace MonitorConfig {
constexpr std::uint32_t kSampleIntervalSeconds = 2;
}  // namespace MonitorConfig

namespace PressureConfig {
// UNVERIFIED: confirm sensor model, divider resistors, wiring, and calibration
// against the actual hardware before relying on pressure readings.
constexpr std::uint8_t kSamplesPerReading = 8;
constexpr double kDividerRatio = 2.0;
constexpr double kMinimumSensorVoltage = 0.5;
constexpr double kMaximumSensorVoltage = 4.5;
constexpr double kMaximumPressurePsi = 150.0;
constexpr double kZeroPressureRawAdcCount = 345.0; // Measured at atmosphere.
constexpr double kZeroPressureToleranceAdcCounts = 2.0;
constexpr double kZeroPressureAdcMilliVolts = 251.8; // Measured at A1.
}  // namespace PressureConfig
