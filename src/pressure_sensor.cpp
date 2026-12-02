#include "pressure_sensor.h"

#include "config.h"

PressureReading pressureFromAdcMilliVolts(std::uint32_t adcMilliVolts) {
    PressureReading reading;
    reading.sensorVoltage =
        static_cast<double>(adcMilliVolts) / 1000.0 *
        PressureConfig::kDividerRatio;
    reading.valid =
        reading.sensorVoltage >= PressureConfig::kMinimumSensorVoltage &&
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
