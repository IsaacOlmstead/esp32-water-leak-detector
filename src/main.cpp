#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <cstring>

#include "dashboard_assets.h"
#include "ota_updater.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

#ifndef WATER_MDNS_HOSTNAME
#define WATER_MDNS_HOSTNAME "barn-water"
#endif

namespace {
WebServer webServer(80);
bool mdnsStarted = false;
bool networkStarted = false;

bool validDate(const String& date) {
    if (date.length() != 10 || date[4] != '-' || date[7] != '-') {
        return false;
    }
    for (unsigned int i = 0; i < date.length(); ++i) {
        if (i != 4 && i != 7 && (date[i] < '0' || date[i] > '9')) {
            return false;
        }
    }
    const int year = date.substring(0, 4).toInt();
    const int month = date.substring(5, 7).toInt();
    const int day = date.substring(8, 10).toInt();
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int days[] = {31, leap ? 29 : 28, 31, 30, 31, 30,
                        31, 31, 30, 31, 30, 31};
    return year >= 1 && month >= 1 && month <= 12 && day >= 1 &&
           day <= days[month - 1];
}

void sendBadRequest(const char* message) {
    webServer.send(400, "application/json",
                   String("{\"error\":\"") + message + "\"}");
}

void setupDashboardRoutes() {
    webServer.on("/", HTTP_GET, [] {
        webServer.send(200, "text/html; charset=utf-8", dashboardIndexHtml());
    });
    webServer.on("/chart.js", HTTP_GET, [] {
        webServer.send(200, "application/javascript; charset=utf-8",
                       dashboardChartJs());
    });
    webServer.on("/api/status", HTTP_GET, [] {
        webServer.send(
            200, "application/json",
            "{\"flow_rate_lpm\":0,\"today_liters\":0,\"lifetime_liters\":0,"
            "\"leak_alert\":false,\"uptime_seconds\":0,\"boot_count\":0,"
            "\"firmware_version\":\"UNVERIFIED\",\"wifi_status\":\"available\","
            "\"sd_status\":\"unavailable\",\"last_updated\":\"\"}");
    });
    webServer.on("/api/history", HTTP_GET, [] {
        if (webServer.args() != 1 || webServer.argName(0) != "range" ||
            (webServer.arg(0) != "24h" && webServer.arg(0) != "14d")) {
            sendBadRequest("range must be 24h or 14d");
            return;
        }
        webServer.send(
            200, "application/json",
            "{\"range\":\"" + webServer.arg(0) +
                "\",\"points\":[],\"daily_totals\":[]}");
    });
    webServer.on("/api/day", HTTP_GET, [] {
        if (webServer.args() != 1 || webServer.argName(0) != "date" ||
            !validDate(webServer.arg(0))) {
            sendBadRequest("date must be a valid YYYY-MM-DD date");
            return;
        }
        webServer.send(200, "application/json",
                       "{\"date\":\"" + webServer.arg(0) +
                           "\",\"samples\":[],\"total_liters\":0}");
    });
    webServer.onNotFound([] {
        if (webServer.uri().startsWith("/api/")) {
            webServer.send(404, "application/json", "{\"error\":\"not found\"}");
        } else {
            webServer.send(404, "text/plain", "Not found");
        }
    });
}

void networkTask(void*) {
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    if (strlen(WATER_WIFI_SSID) != 0) {
        WiFi.begin(WATER_WIFI_SSID, WATER_WIFI_PASSWORD);
    } else {
        Serial.println("UNVERIFIED: Wi-Fi credentials are not configured");
    }
    setupDashboardRoutes();
    webServer.begin();
    for (;;) {
        webServer.handleClient();
        if (WiFi.status() == WL_CONNECTED && !mdnsStarted) {
            if (MDNS.begin(WATER_MDNS_HOSTNAME)) {
                MDNS.addService("http", "tcp", 80);
                Serial.print("Dashboard IP: ");
                Serial.println(WiFi.localIP());
                Serial.print("Dashboard hostname: http://");
                Serial.print(WATER_MDNS_HOSTNAME);
                Serial.println(".local/");
                mdnsStarted = true;
            } else {
                Serial.println("UNVERIFIED: mDNS startup failed");
            }
        }
        taskYIELD();
    }
}
}  // namespace

void setup() {
    Serial.begin(115200);
    Serial.println("ESP32-C3 dashboard network scaffold (UNVERIFIED)");
    xTaskCreate(networkTask, "water-web", 6144, nullptr, 1, nullptr);
    startOtaUpdater();
}

void loop() { taskYIELD(); }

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
        if (result.dashboardAvailable) {
            std::cout << "Dashboard preview: "
                      << (config.outputDirectory / "index.html").string()
                      << " (serve this directory with python3 -m http.server)\n";
        } else {
            std::cout << "Dashboard output error: " << result.dashboardError
                      << '\n';
        }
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