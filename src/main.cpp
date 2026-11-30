#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>

void setup() {
    Serial.begin(115200);
}

void loop() {
    Serial.println("Hello from ESP32-C3 SuperMini over USB");
    delay(1000);
}

#else

#include "config.h"
#include "file_settings_store.h"
#include "flow_monitor.h"
#include "simulator.h"
#include "version.h"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

namespace {
void printUsage(std::ostream& output) {
    output << "Usage: water_monitor [options]\n"
              "Options:\n"
              "  --settings-file PATH           Load/save settings file\n"
              "  --pulses-per-liter N           Calibration (default 330, UNCALIBRATED)\n"
              "  --frequency-offset-hz N|none   Optional sensor frequency offset\n"
              "  --minimum-pulse-width-us N     Simulated input pulse filter\n"
              "  --leak-min-flow-lpm N          Leak threshold\n"
              "  --leak-continuous-hours N      Leak duration (default 2)\n"
              "  --leak-max-gap-minutes N       Permitted short gap\n"
              "  --no-pulse-below-flow-lpm N    Simulate sensor deadband\n"
              "  --constant-flow-lpm N          Use steady simulated flow\n"
              "  --duration-seconds N          Total simulated time (default 120)\n"
              "  --sample-seconds N            Sampling interval (default 10)\n"
              "  --start-utc YYYY-MM-DDTHH:MM:SSZ\n"
              "  --timezone-offset-minutes N   Fixed local UTC offset (default 0)\n"
              "  --output-dir PATH             CSV/state directory (default sim-data)\n"
              "  --state-file PATH             State file override\n"
              "  --wifi-unavailable            Mark Wi-Fi disconnected\n"
              "  --sd-unavailable              Simulate a missing SD card\n"
              "  --clock-unavailable           Use uptime without a calendar time\n"
              "  --restart-after N             Reload state after N samples\n"
              "  --sim-pulse-width-us N         Synthetic pulse width (default 1000)\n"
              "  --current-version X.Y.Z       Current firmware version\n"
              "  --available-version X.Y.Z     Simulated release version\n"
              "  --help                        Show this help\n";
}

template <typename Number>
Number parseNumber(const std::string& value, const std::string& option) {
    Number result{};
    if constexpr (std::is_floating_point_v<Number>) {
        std::size_t consumed = 0;
        try {
            result = static_cast<Number>(std::stod(value, &consumed));
        } catch (const std::exception&) {
            throw std::invalid_argument("invalid numeric value for " + option);
        }
        if (consumed != value.size() || !std::isfinite(result)) {
            throw std::invalid_argument("invalid numeric value for " + option);
        }
    } else {
        const auto parsed =
            std::from_chars(value.data(), value.data() + value.size(), result);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != value.data() + value.size()) {
            throw std::invalid_argument("invalid numeric value for " + option);
        }
    }
    return result;
}

std::string optionValue(int& index, int argc, char** argv) {
    if (index + 1 >= argc) {
        throw std::invalid_argument(std::string("missing value for ") +
                                    argv[index]);
    }
    return argv[++index];
}

SimulatorConfig parseArguments(int argc, char** argv,
                               std::string& currentVersion,
                               std::string& availableVersion) {
    SimulatorConfig config;
    for (int index = 1; index < argc; ++index) {
        const std::string option = argv[index];
        if (option == "--output-dir") {
            config.outputDirectory = optionValue(index, argc, argv);
        } else if (option == "--settings-file") {
            config.settingsFile = optionValue(index, argc, argv);
        } else if (option == "--help") {
            return config;
        }
    }
    if (config.settingsFile.empty()) {
        config.settingsFile = config.outputDirectory / "water_settings.txt";
    }
    config.settings = FileSettingsStore(config.settingsFile).load(config.settings);

    for (int index = 1; index < argc; ++index) {
        const std::string option = argv[index];
        if (option == "--help") {
            printUsage(std::cout);
            std::exit(0);
        } else if (option == "--settings-file") {
            config.settingsFile = optionValue(index, argc, argv);
        } else if (option == "--pulses-per-liter") {
            config.settings.pulsesPerLiter =
                parseNumber<double>(optionValue(index, argc, argv), option);
        } else if (option == "--frequency-offset-hz") {
            const std::string value = optionValue(index, argc, argv);
            if (value == "none") {
                config.settings.frequencyOffsetHz.reset();
            } else {
                config.settings.frequencyOffsetHz =
                    parseNumber<double>(value, option);
            }
        } else if (option == "--minimum-pulse-width-us") {
            config.settings.minimumPulseWidthMicros =
                parseNumber<std::uint32_t>(optionValue(index, argc, argv), option);
        } else if (option == "--leak-min-flow-lpm") {
            config.settings.leakMinFlowLitersPerMinute =
                parseNumber<double>(optionValue(index, argc, argv), option);
        } else if (option == "--leak-continuous-hours") {
            config.settings.leakContinuousHours =
                parseNumber<double>(optionValue(index, argc, argv), option);
        } else if (option == "--leak-max-gap-minutes") {
            config.settings.leakMaxGapMinutes =
                parseNumber<double>(optionValue(index, argc, argv), option);
        } else if (option == "--no-pulse-below-flow-lpm") {
            config.noPulseBelowFlowLitersPerMinute =
                parseNumber<double>(optionValue(index, argc, argv), option);
        } else if (option == "--constant-flow-lpm") {
            config.constantFlowLitersPerMinute =
                parseNumber<double>(optionValue(index, argc, argv), option);
        } else if (option == "--sim-pulse-width-us") {
            config.simulatedPulseWidthMicros =
                parseNumber<std::uint32_t>(optionValue(index, argc, argv), option);
        } else if (option == "--duration-seconds") {
            config.durationSeconds =
                parseNumber<std::uint64_t>(optionValue(index, argc, argv), option);
        } else if (option == "--sample-seconds") {
            config.settings.sampleIntervalSeconds =
                parseNumber<std::uint32_t>(optionValue(index, argc, argv), option);
        } else if (option == "--timezone-offset-minutes") {
            config.settings.localUtcOffsetMinutes =
                parseNumber<int>(optionValue(index, argc, argv), option);
        } else if (option == "--start-utc") {
            config.startTimeUtc = parseIso8601Utc(optionValue(index, argc, argv));
        } else if (option == "--output-dir") {
            config.outputDirectory = optionValue(index, argc, argv);
        } else if (option == "--state-file") {
            config.stateFile = optionValue(index, argc, argv);
        } else if (option == "--wifi-unavailable") {
            config.wifiAvailable = false;
        } else if (option == "--sd-unavailable") {
            config.sdAvailable = false;
        } else if (option == "--clock-unavailable") {
            config.clockAvailable = false;
        } else if (option == "--restart-after") {
            config.restartAfterSamples =
                parseNumber<std::size_t>(optionValue(index, argc, argv), option);
        } else if (option == "--current-version") {
            currentVersion = optionValue(index, argc, argv);
        } else if (option == "--available-version") {
            availableVersion = optionValue(index, argc, argv);
        } else {
            throw std::invalid_argument("unknown option: " + option);
        }
    }
    config.settings.validate();
    if (currentVersion.empty() != availableVersion.empty()) {
        throw std::invalid_argument(
            "provide both --current-version and --available-version");
    }
    return config;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        std::string currentVersion;
        std::string availableVersion;
        const SimulatorConfig config =
            parseArguments(argc, argv, currentVersion, availableVersion);
        const SimulationResult result = runSimulation(config);

        std::cout << "Samples: " << result.sampleCount << '\n'
                  << "Simulated flow range (L/min): "
                  << result.minimumFlowRateLitersPerMinute << " - "
                  << result.maximumFlowRateLitersPerMinute << '\n'
                  << "Lifetime volume (L): " << result.finalState.totalVolumeLiters
                  << '\n'
                  << "Daily volume (L): " << result.finalState.dailyVolumeLiters
                  << '\n';
        if (!result.storageAvailable) {
            std::cout << "Storage error: " << result.storageError << '\n';
        }
        if (!result.persistenceAvailable) {
            std::cout << "State persistence error: "
                      << result.persistenceError << '\n';
        }
        if (!currentVersion.empty()) {
            std::cout << (isNewerVersion(availableVersion, currentVersion)
                              ? "Update available: "
                              : "No newer version: ")
                      << availableVersion << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        printUsage(std::cerr);
        return 1;
    }
}

#endif