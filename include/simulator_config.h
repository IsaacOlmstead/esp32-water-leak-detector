#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include "update_simulator.h"

struct SimulatorConfig {
    MonitorSettings settings;
    std::uint64_t durationSeconds = 120;
    std::optional<std::int64_t> startTimeUtc;
    bool clockAvailable = true;
    bool wifiAvailable = true;
    bool sdAvailable = true;
    std::size_t restartAfterSamples = 0;
    std::uint32_t simulatedPulseWidthMicros = 1000;
    double noPulseBelowFlowLitersPerMinute = 0.0;
    std::optional<double> constantFlowLitersPerMinute;
    std::filesystem::path outputDirectory = "sim-data";
    std::filesystem::path stateFile;
    std::filesystem::path settingsFile;
    std::shared_ptr<UpdateSimulator> updateSimulator;
};
