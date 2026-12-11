#include "pressure_sensor.h"

#include <algorithm>
#include <cmath>

#include "config.h"

PressureReading pressureFromAdcRawCounts(double rawAdcCounts) {
    PressureReading reading;
    if (!std::isfinite(rawAdcCounts) || rawAdcCounts <= 0.0) {
        return reading;
    }

    reading.rawAdcCounts = rawAdcCounts;
    const double adcMilliVoltsPerCount =
        PressureConfig::kZeroPressureAdcMilliVolts /
        PressureConfig::kZeroPressureRawAdcCount;
    const double calibratedRawAdcCounts =
        std::max(rawAdcCounts, PressureConfig::kZeroPressureRawAdcCount);
    const double pressureDeltaVoltage =
        (calibratedRawAdcCounts - PressureConfig::kZeroPressureRawAdcCount) *
        adcMilliVoltsPerCount / 1000.0 * PressureConfig::kDividerRatio;
    reading.sensorVoltage =
        PressureConfig::kMinimumSensorVoltage + pressureDeltaVoltage;
    reading.valid =
        rawAdcCounts >= PressureConfig::kZeroPressureRawAdcCount -
                            PressureConfig::kZeroPressureToleranceAdcCounts &&
        reading.sensorVoltage <= PressureConfig::kMaximumSensorVoltage;
    if (reading.valid) {
        reading.pressurePsi =
            (reading.sensorVoltage - PressureConfig::kMinimumSensorVoltage) *
            PressureConfig::kMaximumPressurePsi /
            (PressureConfig::kMaximumSensorVoltage -
             PressureConfig::kMinimumSensorVoltage);
    }
    return reading;
}
