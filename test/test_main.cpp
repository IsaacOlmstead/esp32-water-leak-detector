#include "csv_logger.h"
#include "csv_format.h"
#include "dashboard.h"
#include "file_settings_store.h"
#include "flow_monitor.h"
#include "flow_sensor_status.h"
#include "hardware_interfaces.h"
#include "leak_detector.h"
#include "ota_startup_validation.h"
#include "pressure_sensor.h"
#include "pulse_width_filter.h"
#include "sd_csv_api.h"
#include "simulator.h"
#include "state_store.h"
#include "update_simulator.h"
#include "version.h"
#include "wifi_failover.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_map>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const std::string& name) {
        const auto uniqueSuffix =
            std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
                ("water-monitor-" + name + "-" + std::to_string(uniqueSuffix));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const {
        return path_;
    }

private:
    std::filesystem::path path_;
};

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void requireNear(double actual, double expected, double tolerance,
                 const std::string& message) {
    require(std::abs(actual - expected) <= tolerance,
            message + ": got " + std::to_string(actual));
}

MonitorSettings settingsWithCalibration(double pulsesPerLiter) {
    MonitorSettings settings;
    settings.pulsesPerLiter = pulsesPerLiter;
    return settings;
}

std::vector<std::uint8_t> bytesFrom(const std::string& value) {
    return {value.begin(), value.end()};
}

class TestSignatureVerifier final : public SignatureVerifier {
public:
    bool verify(const std::string& payload,
                const std::string& signature) const override {
        return !payload.empty() && signature == "valid-test-signature";
    }
};

class FakePulseCounter final : public PulseCounter {
public:
    bool begin(std::uint32_t minimumPulseWidthMicros) override {
        filterWidth = minimumPulseWidthMicros;
        return true;
    }
    std::uint64_t takePulseCount() override {
        const auto count = pulses;
        pulses = 0;
        return count;
    }
    std::string lastError() const override {
        return {};
    }
    std::uint32_t filterWidth = 0;
    std::uint64_t pulses = 0;
};

class FakeClock final : public Clock {
public:
    std::uint64_t uptimeSeconds() const override {
        return uptime;
    }
    std::optional<std::int64_t> utcTimeSeconds() const override {
        return utc;
    }
    std::uint64_t uptime = 0;
    std::optional<std::int64_t> utc;
};

class FakeStorage final : public Storage {
public:
    enum class Failure { None, Begin, Append, Flush };

    explicit FakeStorage(Failure failure = Failure::None) : failure_(failure) {}

    bool begin() override {
        return failAt(Failure::Begin, "injected SD begin failure");
    }
    bool append(const Measurement&) override {
        if (!failAt(Failure::Append, "injected SD write failure")) {
            return false;
        }
        ++rows;
        return true;
    }
    bool flush() override {
        return failAt(Failure::Flush, "injected SD flush failure");
    }
    std::string lastError() const override { return error_; }
    std::size_t rows = 0;

private:
    bool failAt(Failure operation, const std::string& message) {
        if (failure_ != operation) {
            error_.clear();
            return true;
        }
        error_ = message;
        return false;
    }

    Failure failure_;
    std::string error_;
};

class FakeTimeSync final : public TimeSync {
public:
    void beginSynchronization() override { complete = true; }
    std::optional<bool> pollSynchronization() override {
        return complete;
    }
    bool complete = false;
};

class FakeSdCsvRepository final : public SdCsvRepository {
public:
    bool forEachRecord(
        const std::string& date,
        const std::function<void(const SdCsvSample&)>& callback,
        std::string& error) override {
        const auto found = files.find(date);
        if (found == files.end()) {
            return true;
        }
        std::size_t start = found->second.find('\n');
        if (start == std::string::npos) {
            error = "missing CSV header";
            return false;
        }
        ++start;
        while (start < found->second.size()) {
            const std::size_t end = found->second.find('\n', start);
            if (end == std::string::npos) {
                break;
            }
            SdCsvSample sample;
            if (parseSdCsvRecord(found->second.substr(start, end - start),
                                 sample)) {
                callback(sample);
            }
            start = end + 1;
        }
        return true;
    }

    bool readDailyCsv(const std::string& date, std::string& contents,
                      std::string& error) override {
        const auto found = files.find(date);
        if (found == files.end() || failRead) {
            error = "mock SD read failure";
            return false;
        }
        contents = found->second;
        return true;
    }

    bool importDailyCsv(const std::string& date, const std::string& contents,
                        std::string& error) override {
        if (failImport || files.find(date) != files.end()) {
            error = "mock SD import failure";
            return false;
        }
        files.emplace(date, contents);
        return true;
    }

    bool writeExportFile(const std::string& contents,
                         std::string& error) override {
        if (failExport) {
            error = "mock export finalization failure";
            return false;
        }
        exported = contents;
        return true;
    }

    std::unordered_map<std::string, std::string> files;
    std::string exported;
    bool failRead = false;
    bool failImport = false;
    bool failExport = false;
};

std::string makeManifest(const std::vector<std::uint8_t>& firmware,
                         const std::string& version = "1.1.0",
                         const std::string& board = "esp32-c3-supermini",
                         const std::string& signature =
                             "valid-test-signature",
                         const std::string& hashOverride = {}) {
    const std::string hash =
        hashOverride.empty() ? sha256Hex(firmware) : hashOverride;
    return "version=" + version + "\nboard_name=" + board +
           "\nfirmware_filename=water-monitor.bin\nsize=" +
           std::to_string(firmware.size()) + "\nsha256=" + hash +
           "\nsignature=" + signature + "\n";
}

std::shared_ptr<UpdateSimulator> makeUpdater(
    const TestSignatureVerifier& verifier,
    const std::vector<std::uint8_t>& firmware,
    const std::string& manifest,
    std::optional<std::size_t> interruptAfter = std::nullopt,
    SimulatedUpdateFailure failure = SimulatedUpdateFailure::None) {
    auto updater = std::make_shared<UpdateSimulator>(
        "esp32-c3-supermini", "1.0.0", verifier, 3600, 20, 4);
    updater->configureRelease(manifest, firmware, interruptAfter, failure);
    return updater;
}

void requireFailedUpdateContinuesMonitoring(
    const std::shared_ptr<UpdateSimulator>& updater, bool wifiAvailable,
    const std::string& name) {
    const TemporaryDirectory directory("update-" + name);
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 330.0;
    config.durationSeconds = 120;
    config.outputDirectory = directory.path();
    config.constantFlowLitersPerMinute = 2.0;
    config.wifiAvailable = wifiAvailable;
    config.updateSimulator = updater;
    const SimulationResult result = runSimulation(config);
    require(result.sampleCount == 12,
            name + " update failure does not stop sampling");
    require(result.finalState.totalVolumeLiters > 0.0,
            name + " update failure does not stop flow accumulation");
    require(!result.updateError.empty(), name + " reports update failure");
    require(result.dashboardStatus.otaStatus == "failed" &&
                result.dashboardStatus.otaError.find("local diagnostics") !=
                    std::string::npos &&
                result.dashboardStatus.otaError != result.updateError,
            name + " dashboard reports a concise non-diagnostic OTA error");
}

std::string readFile(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) {
        throw std::runtime_error("cannot read test output: " + path.string());
    }
    return {std::istreambuf_iterator<char>(input),
            std::istreambuf_iterator<char>()};
}

std::size_t countOccurrences(const std::string& value,
                             const std::string& search) {
    std::size_t count = 0;
    std::size_t position = 0;
    while ((position = value.find(search, position)) != std::string::npos) {
        ++count;
        position += search.size();
    }
    return count;
}

std::vector<std::string> splitCsvRow(const std::string& row) {
    std::istringstream input(row);
    std::vector<std::string> fields;
    std::string field;
    while (std::getline(input, field, ',')) {
        fields.push_back(field);
    }
    return fields;
}

std::string lastLine(const std::string& text) {
    std::istringstream input(text);
    std::string line;
    std::string last;
    while (std::getline(input, line)) {
        if (!line.empty()) {
            last = line;
        }
    }
    return last;
}

void writeDashboardRow(std::ostream& output, const std::string& timestamp,
                       double flow, double dailyChange) {
    output << timestamp << ',' << flow << ",10,5," << dailyChange
           << ",10,10,true,,,1,\n";
}

void testDashboardDataApiAndPrivacy() {
    const TemporaryDirectory directory("dashboard");
    {
        std::ofstream previous(directory.path() / "water_2026-11-30.csv");
        previous << "timestamp,flow_rate_l_per_min,total_volume_l,daily_volume_l,"
                    "daily_change_l,pulse_count,uptime_seconds,wifi_connected,"
                    "sensor_error,storage_error,boot_count,leak_event\n";
        writeDashboardRow(previous, "2026-11-30T23:59:50+00:00", 2.0, 0.5);
    }
    {
        std::ofstream current(directory.path() / "water_2026-12-01.csv");
        current << "timestamp,flow_rate_l_per_min,total_volume_l,daily_volume_l,"
                   "daily_change_l,pulse_count,uptime_seconds,wifi_connected,"
                   "sensor_error,storage_error,boot_count,leak_event\n";
        writeDashboardRow(current, "2026-12-01T00:00:10+00:00", 4.0, 1.0);
        current << "corrupt,row,that,cannot,be,parsed,at,all\n";
        current << "2026-12-01T00:00:15+00:00,9,10,5,7,10,10,true,,,1\n";
        current << "2026-12-01T00:00:20+00:00,9,10,5,7";
    }

    DashboardStatus status;
    status.flowRateLitersPerMinute = 4.0;
    status.todayLiters = 1.0;
    status.lifetimeLiters = 11.0;
    status.uptimeSeconds = 120;
    status.bootCount = 2;
    status.firmwareVersion = "1.2.3";
    status.sdStatus = "available";
    status.sdMessage = "Card mounted.";
    status.sdError = "Check card seating and power.";
    status.otaStatus = "failed";
    status.otaError = "Update download was interrupted; retry.";
    status.lastUpdated = "2026-12-01T00:00:10+00:00";
    DashboardApi api(directory.path(), status);

    const std::string statusJson = api.statusJson();
    require(statusJson.find("\"flow_rate_lpm\":4") != std::string::npos &&
                statusJson.find("\"sd_status\":\"available\"") !=
                    std::string::npos &&
                statusJson.find("\"sd_message\":\"Card mounted.\"") !=
                    std::string::npos &&
                statusJson.find("\"sd_error\":\"Check card seating and power.\"") !=
                    std::string::npos &&
                statusJson.find("\"ota_status\":\"failed\"") !=
                    std::string::npos &&
                statusJson.find("\"ota_error\":\"Update download was interrupted; retry.\"") !=
                    std::string::npos &&
                statusJson.find("wifi") == std::string::npos,
            "status API exposes required public monitor state");
    const std::string history24 = api.historyJson("24h");
    const std::string history14 = api.historyJson("14d");
    require(countOccurrences(history24, "\"flow_lpm\"") == 288,
            "24-hour history contains 5-minute buckets");
    require(countOccurrences(history14, "\"flow_lpm\"") == 336,
            "14-day history contains hourly buckets");
    require(countOccurrences(history14, "\"volume_l\"") == 14,
            "14-day history includes totals for missing days");
    require(history14.find("\"date\":\"2026-11-30\",\"volume_l\":0.5") !=
                    std::string::npos &&
                history14.find("\"date\":\"2026-12-01\",\"volume_l\":1") !=
                    std::string::npos,
            "daily totals preserve the midnight split across both dates");
    require(countOccurrences(api.dayJson("2026-12-01"), "\"flow_lpm\"") == 1,
            "daily API skips corrupt and unterminated partial CSV rows");
    require(api.dayJson("2026-11-29").find("\"samples\":[]") !=
                std::string::npos,
            "missing daily CSV produces an empty day response");

    const auto emptyDirectory = directory.path() / "empty";
    std::filesystem::create_directories(emptyDirectory);
    DashboardApi emptyApi(emptyDirectory, status);
    require(countOccurrences(emptyApi.historyJson("24h"), "\"flow_lpm\"") ==
                288,
            "empty SD directory returns bounded zero-filled history");
    DashboardStatus clockUnavailable = status;
    clockUnavailable.lastUpdated.clear();
    require(DashboardApi(emptyDirectory, clockUnavailable)
                    .historyJson("14d")
                    .find("\"points\":[]") != std::string::npos,
            "history does not invent dates when the clock is unavailable");
    status.sdStatus = "unavailable";
    DashboardApi unavailableApi(directory.path(), status);
    require(unavailableApi.dayJson("2026-12-01").find("\"samples\":[]") !=
                std::string::npos &&
                unavailableApi.historyJson("14d").find("\"flow_lpm\":0") !=
                    std::string::npos,
            "unavailable SD returns empty history without attempting file reads");

    bool invalidRangeRejected = false;
    try {
        (void)api.historyJson("all");
    } catch (const std::invalid_argument&) {
        invalidRangeRejected = true;
    }
    require(invalidRangeRejected, "history range is validated");
    bool invalidDateRejected = false;
    try {
        (void)api.dayJson("2026-02-30");
    } catch (const std::invalid_argument&) {
        invalidDateRejected = true;
    }
    require(invalidDateRejected, "invalid calendar dates are rejected");

    const std::vector<DashboardRequest> requests = {
        {"GET", "/api/status", ""},
        {"GET", "/api/history", "range=24h"},
        {"GET", "/api/history", "range=14d"},
        {"GET", "/api/day", "date=2026-12-01"},
        {"GET", "/api/day", "date=invalid"},
        {"GET", "/api/history", "range=all"},
        {"GET", "/api/no-such-route", ""},
        {"GET", "/api/status", "unexpected=value"},
        {"POST", "/api/status", ""},
    };
    const std::regex credentialField(
        R"regex("(password|passwd|secret|token|credential|ssid|wi.?fi|wireless|api[_-]?key|private[_-]?key|authorization)"\s*:)regex",
        std::regex_constants::icase);
    for (const auto& request : requests) {
        const DashboardResponse response = api.handle(request);
        require(request.path.rfind("/api/", 0) == 0,
                "privacy check covers only API responses");
        require(!std::regex_search(response.body, credentialField),
                "API response must not contain credential-like fields");
    }
    const std::string dashboardHtml = dashboardIndexHtml();
    require(dashboardHtml.find("OTA UPDATE") != std::string::npos &&
                dashboardHtml.find("otaError") != std::string::npos &&
                dashboardHtml.find("sdError") != std::string::npos,
            "dashboard displays concise OTA and SD status messages");
    const std::regex privateUiTerms(
        R"regex(ssid|password|passwd|secret|api[_-]?key|private[_-]?key)regex",
        std::regex_constants::icase);
    require(!std::regex_search(dashboardHtml, privateUiTerms) &&
                dashboardHtml.find("NETWORK") != std::string::npos,
            "dashboard shows safe network status without credentials");
    require(api.handle({"POST", "/api/status", ""}).statusCode == 405,
            "dashboard API rejects non-GET methods");
    require(api.handle({"GET", "/api/history", "range=24h&admin=true"})
                .statusCode == 400,
            "history rejects extra parameters");
    require(api.handle({"GET", "/", ""}).body.find("Barn water monitor") !=
                std::string::npos,
            "dashboard UI is served at the root route");
    require(api.handle({"GET", "/chart.js", ""}).body.find("1.0.0") !=
                std::string::npos,
            "dashboard serves its pinned local chart script");
}

void testDashboardRejectsCorruptAndOversizedImports() {
    DashboardStatus status;
    status.sdStatus = "available";
    status.lastUpdated = "2026-12-01T12:00:00+00:00";

    const TemporaryDirectory corruptDirectory("dashboard-corrupt");
    const auto corruptFile =
        corruptDirectory.path() / "water_2026-12-01.csv";
    const std::string corruptContents = "wrong-format\nexisting data\n";
    {
        std::ofstream output(corruptFile);
        output << corruptContents;
    }
    DashboardApi corruptApi(corruptDirectory.path(), status);
    const DashboardResponse corruptResponse =
        corruptApi.handle({"GET", "/api/day", "date=2026-12-01"});
    require(corruptResponse.statusCode == 500,
            "dashboard rejects an unexpected CSV header");
    require(readFile(corruptFile) == corruptContents,
            "dashboard import failure never deletes or rewrites source data");

    const TemporaryDirectory oversizedDirectory("dashboard-oversized");
    const auto oversizedFile =
        oversizedDirectory.path() / "water_2026-12-01.csv";
    {
        std::ofstream output(oversizedFile);
        output << kWaterCsvHeader << '\n';
    }
    std::filesystem::resize_file(oversizedFile, kMaxDailyCsvBytes + 1U);
    DashboardApi oversizedApi(oversizedDirectory.path(), status);
    const DashboardResponse oversizedResponse =
        oversizedApi.handle({"GET", "/api/day", "date=2026-12-01"});
    require(oversizedResponse.statusCode == 500,
            "dashboard rejects an oversized daily log");
    require(std::filesystem::file_size(oversizedFile) ==
                kMaxDailyCsvBytes + 1U,
            "oversized source file remains unchanged after rejection");
}

void testFlowAndRollover() {
    const auto endTime = parseIso8601Utc("2026-12-01T00:00:05Z");
    require(endTime.has_value(), "valid UTC timestamp should parse");
    FlowMonitor monitor(settingsWithCalibration(100.0),
                        {7.0, 2.0, "2026-11-30"});
    const Measurement measurement =
        monitor.recordSample(100, 10, endTime, 10, false);

    requireNear(measurement.flowRateLitersPerMinute, 6.0, 1e-9,
                "flow rate conversion");
    requireNear(measurement.totalVolumeLiters, 8.0, 1e-9,
                "lifetime volume survives rollover");
    requireNear(measurement.dailyVolumeLiters, 1.0, 1e-9,
                "entire crossing sample belongs to its endpoint date");
    requireNear(measurement.dailyChangeLiters, 1.0, 1e-9,
                "daily change includes the entire crossing sample");
    require(measurement.localDate == "2026-12-01",
            "local date advances at midnight");
    require(!measurement.wifiConnected,
            "measurement records unavailable Wi-Fi");
    require(monitor.state().localDate == "2026-12-01",
            "persisted daily date advances");
}

void testMidnightSampleIsLoggedAndUptimeContinues() {
    const TemporaryDirectory directory("midnight-row");
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 330.0;
    config.durationSeconds = 120;
    config.settings.sampleIntervalSeconds = 10;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T23:58:00Z");
    config.outputDirectory = directory.path();

    const SimulationResult result = runSimulation(config);
    const std::string previousDay =
        readFile(directory.path() / "water_2026-11-30.csv");
    const std::string newDay =
        readFile(directory.path() / "water_2026-12-01.csv");
    const auto previousFields = splitCsvRow(lastLine(previousDay));
    const auto newFields = splitCsvRow(lastLine(newDay));

    require(previousFields.size() >= 7 && newFields.size() >= 7,
            "midnight CSV rows contain expected columns");
    require(newFields[0] == "2026-12-01T00:00:00+00:00",
            "boundary sample is logged in the endpoint date file");
    const double sampleVolume = std::stod(newFields[5]) / 330.0;
    require(sampleVolume > 0.0, "boundary sample contains pulses");
    requireNear(std::stod(newFields[2]) - std::stod(previousFields[2]),
                sampleVolume, 1e-6,
                "lifetime total includes the boundary sample");
    requireNear(std::stod(newFields[3]), sampleVolume, 1e-6,
                "daily total includes the boundary sample");
    requireNear(std::stod(newFields[4]), sampleVolume, 1e-6,
                "daily change includes the boundary sample");
    require(std::stoull(newFields[6]) == 120,
            "uptime advances through midnight without resetting");
    requireNear(result.finalState.dailyVolumeLiters, sampleVolume, 1e-6,
                "final daily state retains the midnight sample");
}

void testCsvAndOfflineSimulation() {
    const TemporaryDirectory directory("csv");
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 100.0;
    config.durationSeconds = 20;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T12:00:00Z");
    config.outputDirectory = directory.path();
    config.wifiAvailable = false;
    const SimulationResult result = runSimulation(config);
    require(result.sampleCount == 2, "simulation uses configured intervals");
    require(result.storageAvailable, "CSV storage is available");
    const std::string csv =
        readFile(directory.path() / "water_2026-11-30.csv");
    require(csv.find("timestamp,flow_rate_l_per_min,total_volume_l") == 0,
            "CSV header is present");
    require(csv.find("false") != std::string::npos,
            "CSV records offline Wi-Fi");
    require(csv.find("2026-11-30T12:00:10+00:00") != std::string::npos,
            "CSV records ISO 8601 timestamp");

    config.durationSeconds = 30;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T23:59:40Z");
    (void)runSimulation(config);
    require(std::filesystem::exists(directory.path() / "water_2026-12-01.csv"),
            "CSV logger creates a new file at local midnight");
    const std::string appendedCsv =
        readFile(directory.path() / "water_2026-11-30.csv");
    require(countOccurrences(appendedCsv, "timestamp,flow_rate") == 1,
            "repeated runs append without duplicating the CSV header");
}

void testCsvLogRecoveryAndWriteFailures() {
    const TemporaryDirectory directory("csv-recovery");
    const auto csvFile = directory.path() / "water_2026-12-01.csv";
    {
        std::ofstream output(csvFile, std::ios::binary);
        output << kWaterCsvHeader << '\n';
        writeDashboardRow(output, "2026-12-01T00:00:10+00:00", 2.0, 0.5);
        output << "interrupted,partial,record";
    }

    Measurement sample;
    sample.timestamp = "2026-12-01T00:00:20+00:00";
    sample.localDate = "2026-12-01";
    sample.clockAvailable = true;
    sample.flowRateLitersPerMinute = 3.0;
    sample.totalVolumeLiters = 10.5;
    sample.dailyVolumeLiters = 5.5;
    sample.dailyChangeLiters = 0.5;
    sample.pulseCount = 5;
    sample.uptimeSeconds = 20;
    sample.wifiConnected = true;
    sample.bootCount = 1;
    CsvLogger logger(directory.path(), 1);
    require(logger.append(sample).success,
            "logger recovers by separating an interrupted final record");

    DashboardStatus status;
    status.sdStatus = "available";
    status.lastUpdated = sample.timestamp;
    DashboardApi api(directory.path(), status);
    require(countOccurrences(api.dayJson("2026-12-01"), "\"flow_lpm\"") == 2,
            "dashboard ignores interrupted row and reads later complete rows");

    const TemporaryDirectory badDirectory("csv-bad-header");
    const auto badFile = badDirectory.path() / "water_2026-12-01.csv";
    const std::string badContents = "not-a-water-log\nkeep this data\n";
    {
        std::ofstream output(badFile);
        output << badContents;
    }
    CsvLogger badLogger(badDirectory.path(), 1);
    const LogResult rejected = badLogger.append(sample);
    require(!rejected.success &&
                rejected.error.find("invalid header") != std::string::npos,
            "logger rejects an existing file with an unexpected format");
    require(readFile(badFile) == badContents,
            "logger leaves an invalid existing file untouched");

    const TemporaryDirectory failedDirectory("csv-write-failure");
    std::filesystem::create_directory(
        failedDirectory.path() / "water_uptime.csv");
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 100.0;
    config.durationSeconds = 20;
    config.clockAvailable = false;
    config.outputDirectory = failedDirectory.path();
    const SimulationResult result = runSimulation(config);
    require(result.sampleCount == 2 && result.finalState.totalVolumeLiters > 0.0,
            "monitor continues sampling when CSV storage writes fail");
    require(!result.storageAvailable && !result.storageError.empty(),
            "CSV write failure is reported clearly");

    const TemporaryDirectory exportDirectory("dashboard-export-failure");
    const auto statusFile = exportDirectory.path() / "status.json";
    {
        std::ofstream output(statusFile);
        output << "previous-valid-export";
    }
    std::filesystem::create_directory(
        std::filesystem::path(statusFile.string() + ".tmp"));
    SimulatorConfig exportConfig;
    exportConfig.settings.pulsesPerLiter = 100.0;
    exportConfig.durationSeconds = 20;
    exportConfig.outputDirectory = exportDirectory.path();
    const SimulationResult exportResult = runSimulation(exportConfig);
    require(exportResult.sampleCount == 2 &&
                exportResult.finalState.totalVolumeLiters > 0.0,
            "monitor continues when dashboard export fails");
    require(!exportResult.dashboardAvailable &&
                readFile(statusFile) == "previous-valid-export",
            "interrupted dashboard export preserves previous valid output");
}

void testMissingSdContinuesAndClockUnavailable() {
    const TemporaryDirectory directory("no-sd");
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 100.0;
    config.durationSeconds = 20;
    config.outputDirectory = directory.path();
    config.sdAvailable = false;
    config.clockAvailable = false;
    const SimulationResult result = runSimulation(config);
    require(result.sampleCount == 2, "flow simulation continues without SD");
    require(result.finalState.totalVolumeLiters > 0.0,
            "flow continues accumulating without SD");
    require(!result.storageAvailable, "missing SD is reported");
    require(result.storageError == "simulated SD card unavailable",
            "storage failure has a clear message");
    require(!std::filesystem::exists(directory.path() / "water_uptime.csv"),
            "missing SD does not create a CSV file");
}

void testBarnFlowProfile() {
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 100.0;
    config.durationSeconds = 120;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T12:00:00Z");
    config.sdAvailable = false;
    const SimulationResult daytime = runSimulation(config);
    requireNear(daytime.minimumFlowRateLitersPerMinute, 2.0, 0.01,
                "daytime profile includes low demand");
    requireNear(daytime.maximumFlowRateLitersPerMinute, 40.0, 0.01,
                "daytime profile reaches the stated barn peak");

    config.startTimeUtc = parseIso8601Utc("2026-11-30T23:00:00Z");
    const SimulationResult overnight = runSimulation(config);
    require(overnight.minimumFlowRateLitersPerMinute >= 2.0,
            "overnight flow remains around the stated low level");
    require(overnight.maximumFlowRateLitersPerMinute < 3.0,
            "overnight flow stays well below daytime peaks");
}

void testStateRecoveryAndRestart() {
    const TemporaryDirectory directory("restart");
    const auto stateFile = directory.path() / "state.txt";
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 100.0;
    config.durationSeconds = 40;
    config.outputDirectory = directory.path() / "logs";
    config.stateFile = stateFile;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T12:00:00Z");
    config.restartAfterSamples = 2;
    const SimulationResult firstRun = runSimulation(config);
    require(firstRun.sampleCount == 4, "simulation continues after restart");
    const PersistedState recovered = loadState(stateFile);
    requireNear(recovered.totalVolumeLiters,
                firstRun.finalState.totalVolumeLiters, 1e-9,
                "restart state preserves lifetime volume");

    config.durationSeconds = 20;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T12:01:00Z");
    config.restartAfterSamples = 0;
    const SimulationResult secondRun = runSimulation(config);
    require(secondRun.finalState.totalVolumeLiters >
                firstRun.finalState.totalVolumeLiters,
            "a later process recovers and extends lifetime total");
}

void testStateImportAndAtomicSafety() {
    const TemporaryDirectory directory("state-safety");
    const auto stateFile = directory.path() / "state.txt";
    const PersistedState missing = loadState(stateFile);
    require(missing.totalVolumeLiters == 0.0 &&
                missing.dailyVolumeLiters == 0.0 && missing.localDate.empty(),
            "missing state file uses the safe default state");

    {
        std::ofstream output(stateFile);
        output << "WATER_MONITOR_STATE,1\n1.5 0.25 \"2026-12-01\"\n";
    }
    const PersistedState versionOne = loadState(stateFile);
    requireNear(versionOne.totalVolumeLiters, 1.5, 1e-12,
                "supported legacy state format imports");

    const auto requireInvalidState = [&stateFile](const std::string& value,
                                                  const std::string& message) {
        std::ofstream output(stateFile, std::ios::trunc);
        output << value;
        output.close();
        bool rejected = false;
        try {
            (void)loadState(stateFile);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        require(rejected, message);
    };
    requireInvalidState("WATER_MONITOR_STATE,9\n1 0 \"2026-12-01\" 0\n",
                        "unsupported state version is rejected");
    requireInvalidState("WATER_MONITOR_STATE,2\n1 0 \"2026-12-01\"\n",
                        "state file missing a required field is rejected");
    requireInvalidState(
        "WATER_MONITOR_STATE,2\n1 0 \"2026-12-01\" 0 trailing\n",
        "state file with trailing data is rejected");
    requireInvalidState(std::string(4097, 'x'),
                        "oversized state file is rejected");

    const TemporaryDirectory corruptStateDirectory("corrupt-state-monitor");
    const auto corruptStateFile =
        corruptStateDirectory.path() / "state.txt";
    const std::string corruptState = "WATER_MONITOR_STATE,2\npartial";
    {
        std::ofstream output(corruptStateFile);
        output << corruptState;
    }
    SimulatorConfig monitorConfig;
    monitorConfig.durationSeconds = 20;
    monitorConfig.stateFile = corruptStateFile;
    monitorConfig.outputDirectory = corruptStateDirectory.path() / "logs";
    const SimulationResult monitorResult = runSimulation(monitorConfig);
    require(monitorResult.sampleCount == 2 &&
                monitorResult.finalState.totalVolumeLiters > 0.0,
            "monitor continues with safe defaults after corrupt state import");
    require(!monitorResult.persistenceAvailable &&
                readFile(corruptStateFile) == corruptState,
            "corrupt state is reported and never overwritten");

    const PersistedState previous{12.5, 1.25, "2026-12-01", 4};
    saveStateAtomically(stateFile, previous);
    const std::string previousContents = readFile(stateFile);
    const auto temporary = std::filesystem::path(stateFile.string() + ".tmp");
    std::filesystem::create_directory(temporary);
    PersistedState replacement{99.0, 9.0, "2026-12-01", 5};
    bool failedOpen = false;
    try {
        saveStateAtomically(stateFile, replacement);
    } catch (const std::runtime_error&) {
        failedOpen = true;
    }
    require(failedOpen, "state export reports temporary-file open failure");
    require(readFile(stateFile) == previousContents,
            "failed state export preserves the prior valid file");
    std::filesystem::remove(temporary);

#if defined(__linux__)
    std::error_code linkError;
    std::filesystem::create_symlink("/dev/full", temporary, linkError);
    if (!linkError) {
        bool failedFlush = false;
        try {
            saveStateAtomically(stateFile, replacement);
        } catch (const std::runtime_error& error) {
            failedFlush = std::string(error.what()).find("flush") !=
                          std::string::npos;
        }
        require(failedFlush, "state export reports a failed flush");
        require(readFile(stateFile) == previousContents,
                "failed flush preserves the prior valid state export");
        require(!std::filesystem::exists(temporary),
                "failed export removes only the temporary path");
    }
#endif
}

void testMultiDayTotalsAndUptimeAcrossRestart() {
    const TemporaryDirectory directory("multi-day");
    SimulatorConfig config;
    config.settings.pulsesPerLiter = 330.0;
    config.durationSeconds = 60 * 60 * 60;
    config.settings.sampleIntervalSeconds = 6 * 60 * 60;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T00:00:00Z");
    config.outputDirectory = directory.path();
    config.restartAfterSamples = 5;

    const SimulationResult result = runSimulation(config);
    require(result.sampleCount == 10,
            "multi-day run completes across its simulated restart");

    std::vector<std::filesystem::path> csvFiles;
    for (const auto& entry :
         std::filesystem::directory_iterator(directory.path())) {
        if (entry.path().extension() == ".csv") {
            csvFiles.push_back(entry.path());
        }
    }
    std::sort(csvFiles.begin(), csvFiles.end());
    require(csvFiles.size() >= 3,
            "multi-day run creates files spanning at least two midnights");

    double priorLifetimeVolume = 0.0;
    double allDailyChanges = 0.0;
    std::uint64_t previousUptime = 0;
    std::uint64_t previousBootCount = 0;
    std::size_t rowIndex = 0;
    for (const auto& file : csvFiles) {
        std::istringstream input(readFile(file));
        std::string line;
        std::getline(input, line);
        double fileDailyChange = 0.0;
        double finalDailyVolume = 0.0;
        double finalLifetimeVolume = priorLifetimeVolume;
        while (std::getline(input, line)) {
            if (line.empty()) {
                continue;
            }
            const auto fields = splitCsvRow(line);
            require(fields.size() >= 11, "daily CSV row contains usage fields");
            fileDailyChange += std::stod(fields[4]);
            finalDailyVolume = std::stod(fields[3]);
            finalLifetimeVolume = std::stod(fields[2]);
            const std::uint64_t uptime = std::stoull(fields[6]);
            const std::uint64_t bootCount = std::stoull(fields[10]);
            if (bootCount == previousBootCount) {
                require(uptime > previousUptime,
                        "uptime advances within a simulated boot");
            } else {
                require(bootCount == previousBootCount + 1,
                        "CSV boot count increments once at restart");
                require(uptime == config.settings.sampleIntervalSeconds,
                        "uptime resets at the simulated restart");
            }
            previousUptime = uptime;
            previousBootCount = bootCount;
            ++rowIndex;
            if (rowIndex == 5) {
                require(bootCount == 1,
                        "first boot count covers samples before restart");
            }
            if (rowIndex == 6) {
                require(bootCount == 2 &&
                            uptime == config.settings.sampleIntervalSeconds,
                        "new boot is marked and starts uptime at one interval");
            }
        }

        requireNear(fileDailyChange,
                    finalLifetimeVolume - priorLifetimeVolume, 1e-5,
                    "per-file daily changes equal that date's lifetime delta");
        requireNear(finalDailyVolume, fileDailyChange, 1e-5,
                    "final daily volume equals that file's daily changes");
        allDailyChanges += fileDailyChange;
        priorLifetimeVolume = finalLifetimeVolume;
    }

    require(rowIndex == result.sampleCount,
            "all simulated samples appear in the daily CSV files");
    requireNear(allDailyChanges, result.finalState.totalVolumeLiters, 1e-5,
                "daily changes across files equal lifetime volume");
    requireNear(loadState(directory.path() / "water_state.txt").totalVolumeLiters,
                result.finalState.totalVolumeLiters, 1e-5,
                "persisted state survives the multi-day restart");
}

void testSdCsvHistoryImportExportRoutes() {
    const auto dailyCsv = [](const std::string& timestamp,
                             const std::string& flow = "1.25") {
        return std::string(kWaterCsvHeader) + "\n" + timestamp + "," + flow +
               ",2,1,0.5,5,10,true,,,1,\n";
    };
    FakeSdCsvRepository repository;
    const std::string currentCsv =
        dailyCsv("2026-12-01T12:00:00+00:00");
    repository.files.emplace("2026-12-01", currentCsv);
    SdCsvApi api(repository);

    const std::string history =
        api.historyJson("24h", "2026-12-01T12:00:10+00:00");
    require(countOccurrences(history, "\"flow_lpm\"") == 288 &&
                history.find("\"date\":\"2026-12-01\",\"volume_l\":0.5") !=
                    std::string::npos,
            "SD history route returns bounded buckets and daily totals");
    const std::string day = api.dayJson("2026-12-01");
    require(day.find("\"flow_lpm\":1.25") != std::string::npos &&
                day.find("\"truncated\":false") != std::string::npos,
            "SD day route returns validated samples and total summary");

    const std::string importedCsv =
        dailyCsv("2026-11-30T08:00:00+00:00", "0.75");
    api.importCsv("2026-11-30", importedCsv);
    require(repository.files.at("2026-11-30") == importedCsv,
            "valid daily CSV import is stored under its validated date");
    const auto requireImportRejected =
        [&api](const std::string& date, const std::string& contents,
               const std::string& message) {
            bool rejected = false;
            try {
                api.importCsv(date, contents);
            } catch (const std::invalid_argument&) {
                rejected = true;
            }
            require(rejected, message);
        };
    const std::string incompleteCsv =
        dailyCsv("2026-11-29T08:00:00+00:00");
    requireImportRejected(
        "2026-11-29",
        incompleteCsv.substr(0, incompleteCsv.size() - 1),
        "incomplete final CSV record is rejected on import");
    requireImportRejected(
        "2026-11-29",
        dailyCsv("2026-11-28T08:00:00+00:00"),
        "CSV records for a different date are rejected");
    requireImportRejected(
        "2026-11-29",
        dailyCsv("2026-11-29T08:00:00+00:00", "malformed"),
        "malformed CSV records are rejected");
    requireImportRejected(
        "2026-11-29",
        std::string(SdCsvApi::kMaxImportBytes + 1, 'x'),
        "oversized CSV imports are rejected");
    bool duplicateImportRejected = false;
    try {
        api.importCsv("2026-11-30", importedCsv);
    } catch (const std::runtime_error&) {
        duplicateImportRejected = true;
    }
    require(duplicateImportRejected,
            "imports never replace an existing daily log");

    require(api.exportCsv("2026-12-01") == currentCsv &&
                repository.exported == currentCsv,
            "CSV export is validated before its transaction is finalized");
    repository.exported = "previous export";
    repository.failExport = true;
    bool exportFailureReported = false;
    try {
        (void)api.exportCsv("2026-12-01");
    } catch (const std::runtime_error&) {
        exportFailureReported = true;
    }
    require(exportFailureReported &&
                repository.exported == "previous export",
            "failed export preserves the previous valid export");
    require(validStorageApiToken("local-token", "local-token") &&
                !validStorageApiToken("", "") &&
                !validStorageApiToken("local-token", "wrong-token"),
            "storage control routes require a configured matching token");
}

void testClockFormattingAndVersions() {
    const auto utc = parseIso8601Utc("2026-11-30T23:30:00Z");
    require(utc.has_value(), "UTC timestamp parses");
    require(localDateKey(*utc, 60) == "2026-12-01",
            "timezone controls local calendar day");
    require(formatIso8601Local(*utc, -300) ==
                "2026-11-30T18:30:00-05:00",
            "timestamp includes local timezone offset");
    require(isNewerVersion("v1.10.0", "1.9.9"),
            "version comparison is numeric");
    require(!isNewerVersion("1.2.3", "1.2.3"),
            "equal version is not newer");
    bool rejectedInvalidVersion = false;
    try {
        (void)isNewerVersion("latest", "1.0.0");
    } catch (const std::invalid_argument&) {
        rejectedInvalidVersion = true;
    }
    require(rejectedInvalidVersion, "invalid version is rejected");
}

void testSettingsImportAndTransactionalWrite() {
    const TemporaryDirectory directory("settings-safety");
    const auto settingsFile = directory.path() / "monitor.cfg";
    FileSettingsStore store(settingsFile);
    const MonitorSettings defaults = store.load(MonitorSettings{});
    requireNear(defaults.pulsesPerLiter, MonitorSettings{}.pulsesPerLiter,
                1e-12, "missing settings file uses defaults");

    MonitorSettings previous;
    previous.pulsesPerLiter = 275.0;
    store.save(previous);
    const std::string previousContents = readFile(settingsFile);

    const auto requireInvalidSettings =
        [&settingsFile](const std::string& value, const std::string& message) {
            std::ofstream output(settingsFile, std::ios::trunc);
            output << value;
            output.close();
            bool rejected = false;
            try {
                (void)FileSettingsStore(settingsFile).load(MonitorSettings{});
            } catch (const std::runtime_error&) {
                rejected = true;
            }
            require(rejected, message);
        };
    requireInvalidSettings(
        "# Water monitor settings, version 9\npulses_per_liter=275\n",
        "unsupported settings version is rejected");
    requireInvalidSettings(
        "# Water monitor settings, version 1\npulses_per_liter=275\n",
        "settings missing required fields are rejected");
    requireInvalidSettings(std::string(4097, 'x'),
                           "oversized settings import is rejected");

    store.save(previous);
    const auto temporary =
        std::filesystem::path(settingsFile.string() + ".tmp");
    std::filesystem::create_directory(temporary);
    MonitorSettings replacement = previous;
    replacement.pulsesPerLiter = 999.0;
    bool failed = false;
    try {
        store.save(replacement);
    } catch (const std::runtime_error&) {
        failed = true;
    }
    require(failed, "settings export reports a temporary-file failure");
    require(readFile(settingsFile) == previousContents,
            "failed settings export preserves the prior valid file");

    std::filesystem::create_directory(temporary);
    SimulatorConfig monitorConfig;
    monitorConfig.durationSeconds = 20;
    monitorConfig.settingsFile = settingsFile;
    monitorConfig.outputDirectory = directory.path() / "monitor";
    const SimulationResult monitorResult = runSimulation(monitorConfig);
    require(monitorResult.sampleCount == 2 &&
                monitorResult.finalState.totalVolumeLiters > 0.0,
            "monitor continues when settings export storage fails");
    require(!monitorResult.persistenceAvailable &&
                readFile(settingsFile) == previousContents,
            "settings export failure is reported without replacing old data");
}

void testWifiFallbackAndBackoff() {
    WifiFailover failover;
    const auto first = failover.poll(0, false);
    require(first == WifiNetwork::Primary,
            "Wi-Fi failover tries the primary network first");
    require(failover.status(false) ==
                WifiPublicStatus::ConnectingToPrimary,
            "primary connection status is visible without credentials");
    failover.failAttempt(0);
    require(!failover.poll(1999, false).has_value(),
            "Wi-Fi fallback waits through the first backoff");
    const auto second = failover.poll(2000, false);
    require(second == WifiNetwork::Primary,
            "primary gets its second retry before backup");
    failover.failAttempt(2000);
    require(!failover.poll(6999, false).has_value(),
            "second retry uses the longer backoff");
    const auto third = failover.poll(7000, false);
    require(third == WifiNetwork::Primary,
            "primary receives the configured retry limit");
    failover.failAttempt(7000);
    require(!failover.poll(21999, false).has_value(),
            "network switching waits for the final backoff");
    const auto backup = failover.poll(22000, false);
    require(backup == WifiNetwork::Backup &&
                failover.status(false) ==
                    WifiPublicStatus::ConnectingToBackup,
            "backup is tried only after primary retries are exhausted");
    require(std::string(wifiPublicStatusText(
                WifiPublicStatus::ConnectedToBackup)) ==
                "Connected to backup",
            "public network status names the selected profile, not its SSID");

    require(!failover.poll(22001, true).has_value() &&
                failover.status(true) ==
                    WifiPublicStatus::ConnectedToBackup,
            "successful backup connection becomes the active network");
    require(!failover.poll(100000, true).has_value() &&
                failover.status(true) ==
                    WifiPublicStatus::ConnectedToBackup,
            "connected backup is not displaced by primary retries");
    require(!failover.poll(100001, false).has_value(),
            "disconnect begins a bounded retry delay");
    require(failover.poll(102001, false) == WifiNetwork::Backup,
            "reconnect attempts remain on the previously active network");

    WifiFailover exhausted;
    require(exhausted.poll(0, false) == WifiNetwork::Primary,
            "exhaustion test starts with primary");
    exhausted.failAttempt(0);
    require(exhausted.poll(2000, false) == WifiNetwork::Primary,
            "exhaustion test reaches primary retry two");
    exhausted.failAttempt(2000);
    require(exhausted.poll(7000, false) == WifiNetwork::Primary,
            "exhaustion test reaches primary retry three");
    exhausted.failAttempt(7000);
    require(exhausted.poll(22000, false) == WifiNetwork::Backup,
            "exhaustion test reaches backup");
    exhausted.failAttempt(22000);
    require(exhausted.poll(24000, false) == WifiNetwork::Backup,
            "exhaustion test reaches backup retry two");
    exhausted.failAttempt(24000);
    require(exhausted.poll(29000, false) == WifiNetwork::Backup,
            "exhaustion test reaches backup retry three");
    exhausted.failAttempt(29000);
    require(exhausted.initialProfilesExhausted(),
            "emergency network fallback waits until both profiles are exhausted");
}

void testPressureConversionAndRange() {
    const PressureReading low = pressureFromAdcMilliVolts(332);
    require(low.valid, "pressure at the low sensor range is accepted");
    requireNear(low.pressurePsi, 0.05, 0.1,
                "low sensor voltage maps to approximately zero PSI");

    const PressureReading midpoint = pressureFromAdcMilliVolts(1656);
    require(midpoint.valid, "mid-range pressure voltage is accepted");
    requireNear(midpoint.pressurePsi, 75.0, 0.1,
                "midpoint sensor voltage maps to 75 PSI");

    const PressureReading high = pressureFromAdcMilliVolts(2980);
    require(high.valid, "pressure at the high sensor range is accepted");
    requireNear(high.pressurePsi, 150.0, 0.1,
                "high sensor voltage maps to 150 PSI");
    require(!pressureFromAdcMilliVolts(331).valid,
            "voltage below the expected sensor range is a fault");
    require(!pressureFromAdcMilliVolts(2981).valid,
            "voltage above the expected sensor range is a fault");
}

void testPulseWidthFilter() {
    PulseWidthFilter filter;
    require(filter.onEdge(true, 100, 100) == false,
            "filtered pulse waits until its falling edge");
    require(filter.onEdge(false, 150, 100) == false,
            "pulse shorter than the minimum is ignored");
    require(filter.onEdge(true, 200, 100) == false,
            "next rising edge starts a new pulse");
    require(filter.onEdge(false, 300, 100),
            "pulse meeting the minimum width is counted");
    require(filter.onEdge(true, 400, 100) == false &&
                !filter.onEdge(false, 499, 100),
            "narrow pulse is rejected after a valid pulse");

    PulseWidthFilter unfiltered;
    require(unfiltered.onEdge(true, 100, 0),
            "zero-width setting preserves rising-edge counting");
    require(!unfiltered.onEdge(false, 150, 0),
            "zero-width setting does not count the falling edge");
}

void testSettingsStoreAndInterfaces() {
    const TemporaryDirectory directory("settings");
    const auto settingsFile = directory.path() / "monitor.cfg";
    FileSettingsStore store(settingsFile);
    MonitorSettings settings;
    settings.pulsesPerLiter = 325.0;
    settings.frequencyOffsetHz = 3.0;
    settings.minimumPulseWidthMicros = 250;
    settings.sampleIntervalSeconds = 15;
    settings.localUtcOffsetMinutes = -300;
    settings.leakMinFlowLitersPerMinute = 0.4;
    settings.leakContinuousHours = 2.5;
    settings.leakMaxGapMinutes = 4.0;
    store.save(settings);
    const MonitorSettings loaded = store.load(MonitorSettings{});
    requireNear(loaded.pulsesPerLiter, 325.0, 1e-12,
                "settings calibration round-trips");
    require(loaded.frequencyOffsetHz == 3.0 &&
                loaded.sampleIntervalSeconds == 15 &&
                loaded.localUtcOffsetMinutes == -300,
            "settings offset, sampling and timezone round-trip");
    requireNear(loaded.leakContinuousHours, 2.5, 1e-12,
                "leak duration round-trips");
    MonitorSettings invalid = loaded;
    invalid.sampleIntervalSeconds = 0;
    bool invalidSettingsRejected = false;
    try {
        store.save(invalid);
    } catch (const std::invalid_argument&) {
        invalidSettingsRejected = true;
    }
    require(invalidSettingsRejected,
            "settings validation rejects an invalid sample interval");

    FakePulseCounter pulses;
    require(pulses.begin(250) && pulses.filterWidth == 250,
            "pulse counter interface accepts filter settings");
    pulses.pulses = 4;
    require(pulses.takePulseCount() == 4 && pulses.takePulseCount() == 0,
            "pulse counter interface returns and clears sampled pulses");
    FakeClock clock;
    clock.uptime = 12;
    require(clock.uptimeSeconds() == 12 && !clock.utcTimeSeconds().has_value(),
            "clock interface supports uptime without calendar time");
    FakeStorage storage;
    Measurement sample;
    require(storage.begin() && storage.append(sample) && storage.flush() &&
                storage.rows == 1,
            "storage interface supports append and flush");
    FakeStorage failedBegin(FakeStorage::Failure::Begin);
    require(!failedBegin.begin() &&
                failedBegin.lastError() == "injected SD begin failure",
            "storage interface reports mocked initialization failures");
    FakeStorage failedAppend(FakeStorage::Failure::Append);
    require(failedAppend.begin() && !failedAppend.append(sample) &&
                failedAppend.lastError() == "injected SD write failure",
            "storage interface reports mocked write failures");
    FakeStorage failedFlush(FakeStorage::Failure::Flush);
    require(failedFlush.begin() && failedFlush.append(sample) &&
                !failedFlush.flush() &&
                failedFlush.lastError() == "injected SD flush failure",
            "storage interface reports mocked flush failures");
    FakeTimeSync sync;
    sync.beginSynchronization();
    require(sync.pollSynchronization() == true,
            "time-sync interface can report completion asynchronously");
}

void testLeakAlertBehavior() {
    MonitorSettings settings;
    settings.leakMinFlowLitersPerMinute = 0.5;
    settings.leakContinuousHours = 2.0;
    settings.leakMaxGapMinutes = 2.0;

    LeakDetector normalUse(settings);
    for (std::uint64_t start = 0; start < 3 * 3600; start += 60) {
        require(normalUse.update(0.4, start, start + 60) == LeakEvent::None,
                "normal use below threshold does not alert");
    }

    LeakDetector noFlowSensor(settings);
    for (std::uint64_t start = 0; start < 3 * 3600; start += 60) {
        require(noFlowSensor.update(0.0, start, start + 60) ==
                    LeakEvent::None,
                "zero pulses from an absent flow sensor never trigger a leak");
    }

    LeakDetector trickle(settings);
    LeakEvent event = LeakEvent::None;
    for (std::uint64_t start = 0; start < 3 * 3600; start += 60) {
        const auto next = trickle.update(0.63, start, start + 60);
        if (next != LeakEvent::None) {
            event = next;
        }
    }
    require(event == LeakEvent::Started,
            "0.63 L/min steady trickle alerts after two continuous hours");

    LeakDetector shortGap(settings);
    for (std::uint64_t start = 0; start < 3600; start += 60) {
        shortGap.update(0.63, start, start + 60);
    }
    require(shortGap.update(0.0, 3600, 3660) == LeakEvent::None,
            "short gap does not end leak continuity");
    event = LeakEvent::None;
    for (std::uint64_t start = 3660; start < 7200; start += 60) {
        const auto next = shortGap.update(0.63, start, start + 60);
        if (next != LeakEvent::None) {
            event = next;
        }
    }
    require(event == LeakEvent::Started,
            "a sub-limit gap is tolerated in the continuous duration");

    LeakDetector longGap(settings);
    for (std::uint64_t start = 0; start < 3600; start += 60) {
        longGap.update(0.63, start, start + 60);
    }
    require(longGap.update(0.0, 3600, 3781) == LeakEvent::None,
            "long gap resets an unalerted leak candidate");
    event = LeakEvent::None;
    for (std::uint64_t start = 3781; start < 3781 + 2 * 3600; start += 60) {
        const auto next =
            longGap.update(0.63, start,
                           std::min(start + 60, std::uint64_t{3781 + 7200}));
        if (next != LeakEvent::None) {
            event = next;
        }
    }
    require(event == LeakEvent::Started,
            "flow after a long gap must qualify for a fresh full duration");
}

void testStartupAndFlowSensorStatus() {
    require(!otaStartupReady(true, true, true, false),
            "OTA confirmation waits for one completed monitoring cycle");
    const bool pressureFault = true;
    require(pressureFault && otaStartupReady(true, true, true, true),
            "pressure faults do not block confirmation after a completed cycle");
    require(!otaStartupReady(true, false, true, true) &&
                !otaStartupReady(true, true, false, true),
            "OTA confirmation still requires network and monitor task startup");
    require(flowSensorStatus(false, false) == FlowSensorStatus::Unavailable &&
                flowSensorStatus(true, false) ==
                    FlowSensorStatus::NotDetected &&
                flowSensorStatus(true, true) == FlowSensorStatus::Detected,
            "flow status distinguishes unavailable, not detected, and detected");
}

void testSimulatorLeakMidnightAndPulseDeadband() {
    const TemporaryDirectory directory("leak-midnight");
    SimulatorConfig config;
    config.settings.sampleIntervalSeconds = 60;
    config.settings.leakContinuousHours = 3.0;
    config.durationSeconds = 4 * 3600;
    config.startTimeUtc = parseIso8601Utc("2026-11-30T23:00:00Z");
    config.constantFlowLitersPerMinute = 0.63;
    config.outputDirectory = directory.path();
    const SimulationResult result = runSimulation(config);
    require(result.leakAlertCount == 1,
            "steady trickle alerts after its configured duration");
    const std::string decemberCsv =
        readFile(directory.path() / "water_2026-12-01.csv");
    require(decemberCsv.find(",start\n") != std::string::npos,
            "leak alert start is logged after midnight in the new daily file");

    const TemporaryDirectory deadbandDirectory("deadband");
    SimulatorConfig deadband;
    deadband.settings.pulsesPerLiter = 330.0;
    deadband.durationSeconds = 60;
    deadband.constantFlowLitersPerMinute = 0.4;
    deadband.noPulseBelowFlowLitersPerMinute = 0.5;
    deadband.sdAvailable = false;
    deadband.outputDirectory = deadbandDirectory.path();
    const SimulationResult noPulses = runSimulation(deadband);
    requireNear(noPulses.finalState.totalVolumeLiters, 0.0, 1e-12,
                "simulated sensor deadband suppresses pulses below threshold");

    deadband.noPulseBelowFlowLitersPerMinute = 0.0;
    deadband.settings.minimumPulseWidthMicros = 2000;
    deadband.simulatedPulseWidthMicros = 1000;
    deadband.outputDirectory = deadbandDirectory.path() / "filtered";
    const SimulationResult filtered = runSimulation(deadband);
    requireNear(filtered.finalState.totalVolumeLiters, 0.0, 1e-12,
                "minimum pulse width filter rejects synthetic narrow pulses");
}

void testUpdateStateMachineAndFailureCases() {
    const TestSignatureVerifier verifier;
    const auto firmware = bytesFrom("test-firmware-binary");
    require(sha256Hex(bytesFrom("abc")) ==
                "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "SHA-256 implementation matches a known test vector");
    const auto successManifest = makeManifest(firmware);

    auto success = makeUpdater(verifier, firmware, successManifest);
    success->tick(0, true, true, true);
    require(success->state() == UpdateState::Checking,
            "hourly check begins in checking state");
    for (std::uint64_t now = 1;
         now < 20 &&
         success->state() != UpdateState::InstalledPendingConfirm;
         ++now) {
        success->tick(now, true, true, true);
    }
    require(success->state() == UpdateState::InstalledPendingConfirm,
            "verified asset enters pending confirmation");
    success->tick(19, false, true, true, false);
    success->tick(20, false, true, true);
    success->tick(39, false, true, true);
    require(success->state() == UpdateState::Confirmed,
            "update confirms after monitoring runs while Wi-Fi is offline");

    auto badHash = makeUpdater(
        verifier, firmware,
        makeManifest(firmware, "1.1.0", "esp32-c3-supermini",
                     "valid-test-signature", std::string(64, '0')));
    requireFailedUpdateContinuesMonitoring(badHash, true, "bad-hash");

    auto badSignature = makeUpdater(
        verifier, firmware,
        makeManifest(firmware, "1.1.0", "esp32-c3-supermini",
                     "invalid-signature"));
    requireFailedUpdateContinuesMonitoring(badSignature, true,
                                           "bad-signature");

    auto wrongBoard = makeUpdater(
        verifier, firmware,
        makeManifest(firmware, "1.1.0", "other-board"));
    requireFailedUpdateContinuesMonitoring(wrongBoard, true, "wrong-board");

    auto olderVersion = makeUpdater(
        verifier, firmware,
        makeManifest(firmware, "0.9.0"));
    requireFailedUpdateContinuesMonitoring(olderVersion, true, "older-version");

    auto sameVersion = makeUpdater(
        verifier, firmware,
        makeManifest(firmware, "1.0.0"));
    requireFailedUpdateContinuesMonitoring(sameVersion, true, "same-version");

    auto interrupted = makeUpdater(verifier, firmware, successManifest, 5);
    requireFailedUpdateContinuesMonitoring(interrupted, true,
                                           "interrupted-download");

    auto oversizedManifest = makeManifest(firmware);
    const std::string declaredSize =
        "size=" + std::to_string(firmware.size());
    auto abovePreviousSlotManifest = oversizedManifest;
    abovePreviousSlotManifest.replace(
        abovePreviousSlotManifest.find(declaredSize), declaredSize.size(),
        "size=" + std::to_string(0x1B0000 + 1));
    auto abovePreviousSlot =
        makeUpdater(verifier, firmware, abovePreviousSlotManifest);
    abovePreviousSlot->tick(0, true, true, true);
    abovePreviousSlot->tick(1, true, true, true);
    require(abovePreviousSlot->state() == UpdateState::Downloading,
            "manifest size above the previous slot limit is accepted");

    oversizedManifest.replace(
        oversizedManifest.find(declaredSize), declaredSize.size(),
        "size=" + std::to_string(kEsp32C3OtaSlotBytes + 1));
    auto oversized =
        makeUpdater(verifier, firmware, oversizedManifest);
    requireFailedUpdateContinuesMonitoring(oversized, true,
                                           "oversized-image");

    auto oversizedDownload = firmware;
    oversizedDownload.push_back(0);
    auto extraBytes = makeUpdater(verifier, oversizedDownload, successManifest);
    requireFailedUpdateContinuesMonitoring(extraBytes, true,
                                           "oversized-download");

    auto failedWrite = makeUpdater(
        verifier, firmware, successManifest, std::nullopt,
        SimulatedUpdateFailure::FlashWrite);
    requireFailedUpdateContinuesMonitoring(failedWrite, true,
                                           "flash-write-failure");

    auto failedFinalize = makeUpdater(
        verifier, firmware, successManifest, std::nullopt,
        SimulatedUpdateFailure::Finalize);
    requireFailedUpdateContinuesMonitoring(failedFinalize, true,
                                           "finalize-failure");

    auto offline = makeUpdater(verifier, firmware, successManifest);
    requireFailedUpdateContinuesMonitoring(offline, false, "wifi-offline");
    offline->tick(3599, true, true, true);
    require(offline->state() == UpdateState::Idle,
            "offline check is not retried before the hourly interval");
    offline->tick(3610, true, true, true);
    require(offline->state() == UpdateState::Checking,
            "update check is rescheduled on the simulated hourly clock");

    auto storageUnavailable = makeUpdater(verifier, firmware, successManifest);
    for (std::uint64_t now = 0;
         now < 20 &&
         storageUnavailable->state() != UpdateState::InstalledPendingConfirm;
         ++now) {
        storageUnavailable->tick(now, true, true, true);
    }
    storageUnavailable->tick(20, false, false, true);
    require(storageUnavailable->state() ==
                UpdateState::InstalledPendingConfirm,
            "unavailable storage does not reject a valid monitoring startup");
    storageUnavailable->tick(40, false, false, true);
    require(storageUnavailable->state() == UpdateState::Confirmed,
            "update confirms when monitoring runs without storage");

    auto sensorRollback = makeUpdater(verifier, firmware, successManifest);
    for (std::uint64_t now = 0;
         now < 20 &&
         sensorRollback->state() != UpdateState::InstalledPendingConfirm;
         ++now) {
        sensorRollback->tick(now, true, true, true);
    }
    sensorRollback->tick(20, false, true, false);
    require(sensorRollback->state() == UpdateState::RolledBack,
            "failed sensor startup selects simulated rollback");
}
}  // namespace

int main() {
    const std::vector<std::pair<std::string, void (*)()>> tests = {
        {"flow and midnight rollover", testFlowAndRollover},
        {"dashboard APIs, history, and credential privacy",
         testDashboardDataApiAndPrivacy},
        {"dashboard import format and size validation",
         testDashboardRejectsCorruptAndOversizedImports},
        {"SD history, import, and export routes",
         testSdCsvHistoryImportExportRoutes},
        {"midnight allocation and continuous uptime",
         testMidnightSampleIsLoggedAndUptimeContinues},
        {"CSV and offline Wi-Fi", testCsvAndOfflineSimulation},
        {"CSV interrupted-write recovery and failures",
         testCsvLogRecoveryAndWriteFailures},
        {"missing SD and unavailable clock",
         testMissingSdContinuesAndClockUnavailable},
        {"barn flow profile", testBarnFlowProfile},
        {"restart and recovery", testStateRecoveryAndRestart},
        {"state import and transactional export safety",
         testStateImportAndAtomicSafety},
        {"multi-day totals and uptime across restart",
         testMultiDayTotalsAndUptimeAcrossRestart},
        {"clock formatting and version checking",
         testClockFormattingAndVersions},
        {"Wi-Fi fallback ordering and backoff", testWifiFallbackAndBackoff},
        {"pressure conversion and sensor range", testPressureConversionAndRange},
        {"flow pulse-width filtering", testPulseWidthFilter},
        {"settings import and transactional export safety",
         testSettingsImportAndTransactionalWrite},
        {"settings store and hardware interfaces",
         testSettingsStoreAndInterfaces},
        {"OTA startup cycle and absent flow sensor safety",
         testStartupAndFlowSensorStatus},
        {"leak alert timing and gaps", testLeakAlertBehavior},
        {"simulated leak midnight and pulse deadband",
         testSimulatorLeakMidnightAndPulseDeadband},
        {"simulated update state machine and failures",
         testUpdateStateMachineAndFailureCases},
    };

    std::size_t passed = 0;
    for (const auto& test : tests) {
        try {
            test.second();
            ++passed;
            std::cout << "[PASS] " << test.first << '\n';
        } catch (const std::exception& error) {
            std::cerr << "[FAIL] " << test.first << ": " << error.what() << '\n';
            return 1;
        }
    }
    std::cout << passed << " tests passed\n";
    return 0;
}
