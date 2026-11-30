#include "file_settings_store.h"

#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
std::string trim(const std::string& value) {
    const std::size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

double parseDouble(const std::string& value, const std::string& key) {
    std::size_t parsedLength = 0;
    double parsed = 0.0;
    try {
        parsed = std::stod(value, &parsedLength);
    } catch (const std::exception&) {
        throw std::runtime_error("invalid setting value for " + key);
    }
    if (parsedLength != value.size() || !std::isfinite(parsed)) {
        throw std::runtime_error("invalid setting value for " + key);
    }
    return parsed;
}

template <typename Integer>
Integer parseInteger(const std::string& value, const std::string& key) {
    Integer parsed{};
    const auto result =
        std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size()) {
        throw std::runtime_error("invalid setting value for " + key);
    }
    return parsed;
}

std::error_code replaceFile(const std::filesystem::path& source,
                            const std::filesystem::path& destination) {
#ifdef _WIN32
    if (!MoveFileExW(source.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return {static_cast<int>(GetLastError()), std::system_category()};
    }
    return {};
#else
    std::error_code error;
    std::filesystem::rename(source, destination, error);
    return error;
#endif
}
}  // namespace

FileSettingsStore::FileSettingsStore(std::filesystem::path file)
    : file_(std::move(file)) {}

MonitorSettings FileSettingsStore::load(const MonitorSettings& defaults) const {
    defaults.validate();
    std::error_code filesystemError;
    if (!std::filesystem::exists(file_, filesystemError)) {
        if (filesystemError) {
            throw std::runtime_error("cannot inspect settings file: " +
                                     filesystemError.message());
        }
        return defaults;
    }

    std::ifstream input(file_);
    if (!input) {
        throw std::runtime_error("cannot open settings file: " + file_.string());
    }

    MonitorSettings settings = defaults;
    std::unordered_set<std::string> seenKeys;
    std::string line;
    std::size_t lineNumber = 0;
    while (std::getline(input, line)) {
        ++lineNumber;
        const std::string cleanLine = trim(line);
        if (cleanLine.empty() || cleanLine.front() == '#') {
            continue;
        }
        const std::size_t separator = cleanLine.find('=');
        if (separator == std::string::npos) {
            throw std::runtime_error("invalid settings line " +
                                     std::to_string(lineNumber));
        }
        const std::string key = trim(cleanLine.substr(0, separator));
        const std::string value = trim(cleanLine.substr(separator + 1));
        if (!seenKeys.insert(key).second) {
            throw std::runtime_error("duplicate setting: " + key);
        }

        if (key == "pulses_per_liter") {
            settings.pulsesPerLiter = parseDouble(value, key);
        } else if (key == "frequency_offset_hz") {
            if (value == "none") {
                settings.frequencyOffsetHz.reset();
            } else {
                settings.frequencyOffsetHz = parseDouble(value, key);
            }
        } else if (key == "minimum_pulse_width_us") {
            settings.minimumPulseWidthMicros =
                parseInteger<std::uint32_t>(value, key);
        } else if (key == "sample_interval_seconds") {
            settings.sampleIntervalSeconds =
                parseInteger<std::uint32_t>(value, key);
        } else if (key == "local_utc_offset_minutes") {
            settings.localUtcOffsetMinutes = parseInteger<int>(value, key);
        } else if (key == "leak_min_flow_lpm") {
            settings.leakMinFlowLitersPerMinute = parseDouble(value, key);
        } else if (key == "leak_continuous_hours") {
            settings.leakContinuousHours = parseDouble(value, key);
        } else if (key == "leak_max_gap_minutes") {
            settings.leakMaxGapMinutes = parseDouble(value, key);
        } else {
            throw std::runtime_error("unknown setting: " + key);
        }
    }

    settings.validate();
    return settings;
}

void FileSettingsStore::save(const MonitorSettings& settings) const {
    settings.validate();
    if (!file_.parent_path().empty()) {
        std::error_code directoryError;
        std::filesystem::create_directories(file_.parent_path(), directoryError);
        if (directoryError) {
            throw std::runtime_error("cannot create settings directory: " +
                                     directoryError.message());
        }
    }

    std::filesystem::path temporary = file_;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::out | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot open temporary settings file: " +
                                     temporary.string());
        }
        output.imbue(std::locale::classic());
        output << "# Water monitor settings, version 1\n"
               << std::setprecision(17)
               << "pulses_per_liter=" << settings.pulsesPerLiter << '\n'
               << "frequency_offset_hz=";
        if (settings.frequencyOffsetHz.has_value()) {
            output << *settings.frequencyOffsetHz;
        } else {
            output << "none";
        }
        output << '\n'
               << "minimum_pulse_width_us="
               << settings.minimumPulseWidthMicros << '\n'
               << "sample_interval_seconds=" << settings.sampleIntervalSeconds
               << '\n'
               << "local_utc_offset_minutes=" << settings.localUtcOffsetMinutes
               << '\n'
               << "leak_min_flow_lpm="
               << settings.leakMinFlowLitersPerMinute << '\n'
               << "leak_continuous_hours=" << settings.leakContinuousHours
               << '\n'
               << "leak_max_gap_minutes=" << settings.leakMaxGapMinutes << '\n';
        output.flush();
        if (!output) {
            throw std::runtime_error("failed while writing settings file: " +
                                     temporary.string());
        }
    }

    const std::error_code renameError = replaceFile(temporary, file_);
    if (renameError) {
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        throw std::runtime_error("cannot replace settings file: " +
                                 renameError.message());
    }
}
