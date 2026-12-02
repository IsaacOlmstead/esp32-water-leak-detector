#include "simulator.h"

#include "csv_logger.h"
#include "dashboard.h"
#include "file_safety.h"
#include "file_settings_store.h"
#include "flow_monitor.h"
#include "leak_detector.h"
#include "state_store.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <memory>
#include <stdexcept>

namespace {
double simulatedFlowRate(std::optional<std::int64_t> sampleStartUtc,
                         std::uint32_t intervalSeconds,
                         std::uint64_t elapsedSeconds,
                         int timezoneOffsetMinutes) {
    bool overnight = false;
    if (sampleStartUtc.has_value()) {
        constexpr std::int64_t secondsPerDay = 86400;
        const std::int64_t localMidpoint =
            *sampleStartUtc + static_cast<std::int64_t>(intervalSeconds / 2) +
            static_cast<std::int64_t>(timezoneOffsetMinutes) * 60;
        std::int64_t secondsOfDay = localMidpoint % secondsPerDay;
        if (secondsOfDay < 0) {
            secondsOfDay += secondsPerDay;
        }
        const std::int64_t minuteOfDay = secondsOfDay / 60;
        overnight = minuteOfDay >= 21 * 60 || minuteOfDay < 6 * 60;
    }

    constexpr double pi = 3.14159265358979323846;
    const double midpointSeconds =
        static_cast<double>(elapsedSeconds) + intervalSeconds / 2.0;
    if (overnight) {
        const double quietVariation =
            0.5 + 0.5 * std::sin(2.0 * pi * midpointSeconds / 180.0);
        return 2.0 + 0.8 * quietVariation;
    }

    const double activity =
        std::max(0.0, std::sin(2.0 * pi * midpointSeconds / 180.0));
    return 2.0 + 38.0 * std::pow(activity, 8.0);
}

void validateConfig(const SimulatorConfig& config) {
    config.settings.validate();
    if (config.durationSeconds == 0) {
        throw std::invalid_argument(
            "duration must be greater than zero");
    }
    if (!std::isfinite(config.noPulseBelowFlowLitersPerMinute) ||
        config.noPulseBelowFlowLitersPerMinute < 0.0) {
        throw std::invalid_argument(
            "no-pulse flow threshold must be finite and non-negative");
    }
    if (config.constantFlowLitersPerMinute.has_value() &&
        (!std::isfinite(*config.constantFlowLitersPerMinute) ||
         *config.constantFlowLitersPerMinute < 0.0)) {
        throw std::invalid_argument(
            "constant simulated flow must be finite and non-negative");
    }
}
}  // namespace

SimulationResult runSimulation(const SimulatorConfig& config) {
    validateConfig(config);
    SimulationResult result;
    if (!config.settingsFile.empty()) {
        try {
            FileSettingsStore(config.settingsFile).save(config.settings);
        } catch (const std::exception& error) {
            result.persistenceAvailable = false;
            result.persistenceError = error.what();
        }
    }

    std::filesystem::path stateFile = config.stateFile;
    if (stateFile.empty()) {
        stateFile = config.outputDirectory / "water_state.txt";
    }

    PersistedState initialState;
    try {
        initialState = loadState(stateFile);
    } catch (const std::exception& error) {
        result.persistenceAvailable = false;
        result.persistenceError = error.what();
    }
    ++initialState.bootCount;
    FlowMonitor monitor(config.settings, initialState);
    LeakDetector leakDetector(config.settings);

    std::unique_ptr<CsvLogger> logger;
    if (config.sdAvailable) {
        try {
            logger = std::make_unique<CsvLogger>(config.outputDirectory);
        } catch (const std::exception& error) {
            result.storageAvailable = false;
            result.storageError = error.what();
        }
    } else {
        result.storageAvailable = false;
        result.storageError = "simulated SD card unavailable";
    }

    std::optional<std::int64_t> startTime = config.startTimeUtc;
    if (config.clockAvailable && !startTime.has_value()) {
        startTime = std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    }
    if (!config.clockAvailable) {
        startTime.reset();
    }

    std::uint64_t elapsedSeconds = 0;
    std::uint64_t bootElapsedSeconds = 0;
    double fractionalPulse = 0.0;
    std::size_t sampleIndex = 0;
    bool leakAlertActive = false;
    while (elapsedSeconds < config.durationSeconds) {
        const auto intervalSeconds = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(
                config.settings.sampleIntervalSeconds,
                config.durationSeconds - elapsedSeconds));
        const auto sampleStart = startTime.has_value()
                                     ? std::optional<std::int64_t>(
                                           *startTime + static_cast<std::int64_t>(
                                                            elapsedSeconds))
                                     : std::nullopt;
        const double flowLitersPerMinute =
            config.constantFlowLitersPerMinute.value_or(simulatedFlowRate(
                sampleStart, intervalSeconds, elapsedSeconds,
                config.settings.localUtcOffsetMinutes));
        const double generatedFrequencyHz =
            flowLitersPerMinute * config.settings.pulsesPerLiter / 60.0 -
            config.settings.frequencyOffsetHz.value_or(0.0);
        const double exactPulses =
            std::max(0.0, generatedFrequencyHz) * intervalSeconds +
            fractionalPulse;
        const auto generatedPulseCount =
            static_cast<std::uint64_t>(std::floor(exactPulses));
        fractionalPulse = exactPulses -
                          static_cast<double>(generatedPulseCount);
        const auto pulseCount =
            flowLitersPerMinute < config.noPulseBelowFlowLitersPerMinute ||
                    config.simulatedPulseWidthMicros <
                        config.settings.minimumPulseWidthMicros
                ? 0
                : generatedPulseCount;
        const std::optional<std::int64_t> endTime =
            startTime.has_value()
                ? std::optional<std::int64_t>(
                      *startTime + static_cast<std::int64_t>(elapsedSeconds) +
                      intervalSeconds)
                : std::nullopt;

        Measurement measurement = monitor.recordSample(
            pulseCount, intervalSeconds, endTime,
            bootElapsedSeconds + intervalSeconds, config.wifiAvailable);
        measurement.bootCount = monitor.state().bootCount;
        const LeakEvent leakEvent = leakDetector.update(
            measurement.flowRateLitersPerMinute, elapsedSeconds,
            elapsedSeconds + intervalSeconds);
        if (leakEvent == LeakEvent::Started) {
            measurement.leakEvent = "start";
            ++result.leakAlertCount;
            leakAlertActive = true;
        } else if (leakEvent == LeakEvent::Ended) {
            measurement.leakEvent = "end";
            ++result.leakAlertEndCount;
            leakAlertActive = false;
        }
        result.dashboardStatus.flowRateLitersPerMinute =
            measurement.flowRateLitersPerMinute;
        result.dashboardStatus.leakAlert = leakAlertActive;
        result.dashboardStatus.uptimeSeconds = measurement.uptimeSeconds;
        result.dashboardStatus.lastUpdated = measurement.timestamp == "unavailable"
                                                 ? std::string{}
                                                 : measurement.timestamp;

        if (sampleIndex == 0) {
            result.minimumFlowRateLitersPerMinute = flowLitersPerMinute;
        } else {
            result.minimumFlowRateLitersPerMinute =
                std::min(result.minimumFlowRateLitersPerMinute,
                         flowLitersPerMinute);
        }
        result.maximumFlowRateLitersPerMinute =
            std::max(result.maximumFlowRateLitersPerMinute,
                     flowLitersPerMinute);

        if (logger && result.storageAvailable) {
            const LogResult logResult = logger->append(measurement);
            if (!logResult.success) {
                result.storageAvailable = false;
                result.storageError = logResult.error;
            }
        }

        if (result.persistenceAvailable) {
            try {
                saveStateAtomically(stateFile, monitor.state());
            } catch (const std::exception& error) {
                result.persistenceAvailable = false;
                result.persistenceError = error.what();
            }
        }

        elapsedSeconds += intervalSeconds;
        bootElapsedSeconds += intervalSeconds;
        ++sampleIndex;
        ++result.sampleCount;

        if (config.updateSimulator) {
            config.updateSimulator->tick(
                elapsedSeconds, config.wifiAvailable,
                result.storageAvailable, true, true);
        }

        if (config.restartAfterSamples > 0 &&
            sampleIndex == config.restartAfterSamples &&
            result.persistenceAvailable) {
            PersistedState restartedState = loadState(stateFile);
            ++restartedState.bootCount;
            monitor = FlowMonitor(config.settings, restartedState);
            bootElapsedSeconds = 0;
            try {
                saveStateAtomically(stateFile, monitor.state());
            } catch (const std::exception& error) {
                result.persistenceAvailable = false;
                result.persistenceError = error.what();
            }
        }
    }

    if (logger && result.storageAvailable) {
        const LogResult flushResult = logger->flush();
        if (!flushResult.success) {
            result.storageAvailable = false;
            result.storageError = flushResult.error;
        }
    }
    result.finalState = monitor.state();
    result.dashboardStatus.todayLiters = result.finalState.dailyVolumeLiters;
    result.dashboardStatus.lifetimeLiters = result.finalState.totalVolumeLiters;
    result.dashboardStatus.bootCount = result.finalState.bootCount;
    result.dashboardStatus.sdStatus =
        result.storageAvailable ? "available" : "unavailable";
    if (!result.storageAvailable) {
        result.dashboardStatus.sdError =
            "Check storage availability; monitoring continued.";
    }
    if (config.updateSimulator) {
        result.updateState = config.updateSimulator->state();
        result.updateError = config.updateSimulator->lastError();
        result.dashboardStatus.otaStatus =
            result.updateError.empty() ? updateStateName(result.updateState)
                                       : "failed";
        if (!result.updateError.empty()) {
            result.dashboardStatus.otaError =
                "Update not installed; check local diagnostics and retry.";
        }
    }
    try {
        std::filesystem::create_directories(config.outputDirectory);
        const DashboardApi dashboard(config.outputDirectory,
                                     result.dashboardStatus);
        const std::pair<const char*, std::string> files[] = {
            {"status.json", dashboard.statusJson()},
            {"history.json", dashboard.historyJson("14d")},
            {"history-24h.json", dashboard.historyJson("24h")},
            {"index.html", dashboardIndexHtml()},
            {"chart.js", dashboardChartJs()},
        };
        for (const auto& file : files) {
            file_safety::writeAtomically(
                config.outputDirectory / file.first, file.second,
                std::string("dashboard file ") + file.first);
        }
    } catch (const std::exception& error) {
        result.dashboardAvailable = false;
        result.dashboardError = error.what();
    }
    return result;
}
