#pragma once

#include <cstdint>

struct PressureReading {
    bool valid = false;
    double sensorVoltage = 0.0;
    double pressurePsi = 0.0;
};

PressureReading pressureFromAdcMilliVolts(std::uint32_t adcMilliVolts);
