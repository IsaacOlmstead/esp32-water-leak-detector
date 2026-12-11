#pragma once

#include <cstdint>

struct PressureReading {
    bool valid = false;
    double rawAdcCounts = 0.0;
    double sensorVoltage = 0.0;
    double pressurePsi = 0.0;
};

PressureReading pressureFromAdcRawCounts(double rawAdcCounts);
