#include "file_settings_store.h"

#include "file_safety.h"

#include <charconv>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace {
constexpr const char* kSettingsHeader =
    "# Water monitor settings, version 1";
constexpr std::size_t kMaxSettingsFileBytes = 4096;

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

    const std::string contents = file_safety::readBounded(
        file_, kMaxSettingsFileBytes, "settings file");
    std::istringstream input(contents);

    MonitorSettings settings = defaults;
    std::unordered_set<std::string> seenKeys;
    std::string line;
    std::size_t lineNumber = 0;
    if (!std::getline(input, line)) {
        throw std::runtime_error("settings file is invalid: " +
                                 file_.string());
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (line != kSettingsHeader) {
        throw std::runtime_error(
            "settings file has an unsupported format or version: " +
            file_.string());
    }
    lineNumber = 1;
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

    static const std::unordered_set<std::string> requiredKeys = {
        "pulses_per_liter",
        "frequency_offset_hz",
        "minimum_pulse_width_us",
        "sample_interval_seconds",
        "local_utc_offset_minutes",
        "leak_min_flow_lpm",
        "leak_continuous_hours",
        "leak_max_gap_minutes",
    };
    if (seenKeys != requiredKeys) {
        throw std::runtime_error("settings file is missing required fields: " +
                                 file_.string());
    }
    if (input.bad()) {
        throw std::runtime_error("cannot read settings file: " +
                                 file_.string());
    }
    settings.validate();
    return settings;
}

void FileSettingsStore::save(const MonitorSettings& settings) const {
    settings.validate();
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << kSettingsHeader << '\n' << std::setprecision(17)
           << "pulses_per_liter=" << settings.pulsesPerLiter << '\n'
           << "frequency_offset_hz=";
    if (settings.frequencyOffsetHz.has_value()) {
        output << *settings.frequencyOffsetHz;
    } else {
        output << "none";
    }
    output << '\n'
           << "minimum_pulse_width_us=" << settings.minimumPulseWidthMicros
           << '\n'
           << "sample_interval_seconds=" << settings.sampleIntervalSeconds
           << '\n'
           << "local_utc_offset_minutes=" << settings.localUtcOffsetMinutes
           << '\n'
           << "leak_min_flow_lpm=" << settings.leakMinFlowLitersPerMinute
           << '\n'
           << "leak_continuous_hours=" << settings.leakContinuousHours << '\n'
           << "leak_max_gap_minutes=" << settings.leakMaxGapMinutes << '\n';
    file_safety::writeAtomically(file_, output.str(), "settings file");
}
