#include <exception>
#include <stdexcept>

#if defined(ARDUINO_ARCH_ESP32)

#include <Arduino.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <esp_system.h>
#include <errno.h>
#include <lwip/sockets.h>
#include <time.h>

#include "config.h"
#include "dashboard_assets.h"
#include "esp32_adapters.h"
#include "flow_sensor_status.h"
#include "flow_monitor.h"
#include "leak_detector.h"
#include "ntfy_notification.h"
#include "ntfy_root_ca.h"
#include "pressure_sensor.h"
#include "sd_csv_api.h"
#include "wifi_failover.h"

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

#ifndef WATER_MDNS_HOSTNAME
#define WATER_MDNS_HOSTNAME "barn-water"
#endif

#ifndef WATER_FIRMWARE_VERSION
#define WATER_FIRMWARE_VERSION "1.0.0"
#endif

#ifndef WATER_WIFI_BACKUP_SSID
#define WATER_WIFI_BACKUP_SSID "YOUR_BACKUP_WIFI_SSID"
#endif

#ifndef WATER_WIFI_BACKUP_PASSWORD
#define WATER_WIFI_BACKUP_PASSWORD ""
#endif

#ifndef WATER_STORAGE_API_TOKEN
#define WATER_STORAGE_API_TOKEN ""
#endif

#ifndef WATER_NTFY_TOPIC
#define WATER_NTFY_TOPIC ""
#endif

namespace {
struct RuntimeStatus {
    double flowRateLitersPerMinute = 0.0;
    double todayLiters = 0.0;
    double lifetimeLiters = 0.0;
    bool leakAlert = false;
    double pressurePsi = 0.0;
    double pressureRawAdc = 0.0;
    bool pressureSampled = false;
    bool pressureValid = false;
    std::uint64_t uptimeSeconds = 0;
    std::uint64_t bootCount = 0;
    char lastUpdated[32]{};
};

struct MonitorContext {
    MonitorSettings settings;
    PersistedState initialState;
};

class ReliableWebServer : public WebServer {
public:
    explicit ReliableWebServer(int port) : WebServer(port) {}

protected:
    size_t _currentClientWrite(const char* bytes, size_t length) override {
        size_t bytesSent = 0;
        int socketError = 0;
        const int socketFd = _currentClient.fd();
        const std::uint32_t startedAt = millis();
        int noProgressRetries = 0;
        constexpr std::uint32_t kWriteTimeoutMs = HTTP_MAX_SEND_WAIT;
        constexpr std::uint32_t kPollIntervalMs = 1000;
        constexpr int kMaxNoProgressRetries = 10;

        if (socketFd < 0) {
            socketError = EBADF;
        }

        while (socketFd >= 0 && bytesSent < length) {
            const std::uint32_t elapsed = millis() - startedAt;
            if (elapsed >= kWriteTimeoutMs) {
                socketError = ETIMEDOUT;
                break;
            }

            const ssize_t written =
                ::send(socketFd, bytes + bytesSent, length - bytesSent,
                       MSG_DONTWAIT);
            if (written > 0) {
                bytesSent += static_cast<size_t>(written);
                noProgressRetries = 0;
                continue;
            }

            const int sendError = written < 0 ? errno : 0;
            if (written < 0 && sendError != EAGAIN &&
                sendError != EWOULDBLOCK && sendError != EINTR) {
                socketError = sendError;
                break;
            }

            if (noProgressRetries >= kMaxNoProgressRetries) {
                socketError = sendError == 0 ? ETIMEDOUT : sendError;
                break;
            }

            const std::uint32_t remainingMs = kWriteTimeoutMs - elapsed;
            const std::uint32_t pollMs =
                remainingMs < kPollIntervalMs ? remainingMs
                                              : kPollIntervalMs;
            fd_set writeSet;
            FD_ZERO(&writeSet);
            FD_SET(socketFd, &writeSet);
            struct timeval timeout {};
            timeout.tv_sec = pollMs / 1000;
            timeout.tv_usec = (pollMs % 1000) * 1000;
            const int ready =
                select(socketFd + 1, nullptr, &writeSet, nullptr, &timeout);
            ++noProgressRetries;
            if (ready < 0 && errno != EINTR) {
                socketError = errno;
                break;
            }
        }

        if (bytesSent != length) {
            Serial.printf(
                "HTTP response write incomplete: attempted=%llu written=%llu fd=%d errno=%d\n",
                static_cast<unsigned long long>(length),
                static_cast<unsigned long long>(bytesSent), socketFd,
                socketError);
        }
        return bytesSent;
    }
};

ReliableWebServer webServer(80);
bool mdnsStarted = false;
std::atomic<bool> sdMounted{false};
std::atomic<bool> sdLoggingDegraded{false};
std::atomic<bool> sensorReady{false};
std::atomic<bool> flowPulseObserved{false};
std::atomic<WifiPublicStatus> wifiStatus{WifiPublicStatus::WaitingForPrimary};
std::atomic<WifiNetwork> currentWifiNetwork{WifiNetwork::Primary};
std::atomic<bool> wifiConnected{false};
std::atomic<bool> wifiAttemptFailed{false};
std::atomic<std::uint8_t> lastDisconnectReason{0};
RuntimeStatus runtimeStatus;
MonitorContext monitorContext;
QueueHandle_t storageQueue = nullptr;
QueueHandle_t ntfyQueue = nullptr;
SemaphoreHandle_t sdAccessMutex = nullptr;
portMUX_TYPE runtimeStatusMux = portMUX_INITIALIZER_UNLOCKED;

String dashboardStatusJson();

struct QueuedMeasurement {
    double flowRateLitersPerMinute;
    double totalVolumeLiters;
    double dailyVolumeLiters;
    double dailyChangeLiters;
    std::uint64_t pulseCount;
    std::uint64_t uptimeSeconds;
    std::uint64_t bootCount;
    bool clockAvailable;
    bool wifiConnected;
    char timestamp[32];
    char localDate[11];
    char sensorError[96];
    char leakEvent[8];
};

template <std::size_t Size>
void copyBounded(char (&destination)[Size], const std::string& source) {
    std::strncpy(destination, source.c_str(), Size - 1);
    destination[Size - 1] = '\0';
}

QueuedMeasurement queuedMeasurement(const Measurement& measurement) {
    QueuedMeasurement queued{};
    queued.flowRateLitersPerMinute = measurement.flowRateLitersPerMinute;
    queued.totalVolumeLiters = measurement.totalVolumeLiters;
    queued.dailyVolumeLiters = measurement.dailyVolumeLiters;
    queued.dailyChangeLiters = measurement.dailyChangeLiters;
    queued.pulseCount = measurement.pulseCount;
    queued.uptimeSeconds = measurement.uptimeSeconds;
    queued.bootCount = measurement.bootCount;
    queued.clockAvailable = measurement.clockAvailable;
    queued.wifiConnected = measurement.wifiConnected;
    copyBounded(queued.timestamp, measurement.timestamp);
    copyBounded(queued.localDate, measurement.localDate);
    copyBounded(queued.sensorError, measurement.sensorError);
    copyBounded(queued.leakEvent, measurement.leakEvent);
    return queued;
}

Measurement measurementFromQueue(const QueuedMeasurement& queued) {
    Measurement measurement;
    measurement.flowRateLitersPerMinute = queued.flowRateLitersPerMinute;
    measurement.totalVolumeLiters = queued.totalVolumeLiters;
    measurement.dailyVolumeLiters = queued.dailyVolumeLiters;
    measurement.dailyChangeLiters = queued.dailyChangeLiters;
    measurement.pulseCount = queued.pulseCount;
    measurement.uptimeSeconds = queued.uptimeSeconds;
    measurement.bootCount = queued.bootCount;
    measurement.clockAvailable = queued.clockAvailable;
    measurement.wifiConnected = queued.wifiConnected;
    measurement.timestamp = queued.timestamp;
    measurement.localDate = queued.localDate;
    measurement.sensorError = queued.sensorError;
    measurement.leakEvent = queued.leakEvent;
    return measurement;
}

bool validPersistedState(const PersistedState& state) {
    if (!std::isfinite(state.totalVolumeLiters) ||
        !std::isfinite(state.dailyVolumeLiters) ||
        state.totalVolumeLiters < 0.0 || state.dailyVolumeLiters < 0.0) {
        return false;
    }
    if (state.localDate.empty()) {
        return true;
    }
    try {
        (void)parseIso8601Utc(state.localDate + "T00:00:00Z");
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    }
}

PersistedState loadPersistedState() {
    PersistedState state;
    Preferences preferences;
    if (!preferences.begin("water-monitor", false)) {
        Serial.println("NVS state unavailable; using zeroed monitor totals");
        state.bootCount = 1;
        return state;
    }

    state.totalVolumeLiters = preferences.getDouble("total_l", 0.0);
    state.dailyVolumeLiters = preferences.getDouble("daily_l", 0.0);
    state.localDate = preferences.getString("local_date", "").c_str();
    state.bootCount = preferences.getULong64("boot_count", 0) + 1;
    const std::size_t savedBootCount =
        preferences.putULong64("boot_count", state.bootCount);
    preferences.end();

    if (savedBootCount == 0) {
        Serial.println("NVS boot count could not be saved");
    }
    if (!validPersistedState(state)) {
        Serial.println("NVS monitor state was invalid; resetting totals");
        state.totalVolumeLiters = 0.0;
        state.dailyVolumeLiters = 0.0;
        state.localDate.clear();
    }
    return state;
}

bool savePersistedState(const PersistedState& state) {
    Preferences preferences;
    if (!preferences.begin("water-monitor", false)) {
        return false;
    }
    const std::size_t totalSaved =
        preferences.putDouble("total_l", state.totalVolumeLiters);
    const std::size_t dailySaved =
        preferences.putDouble("daily_l", state.dailyVolumeLiters);
    const bool dateSaved =
        state.localDate.empty()
            ? (!preferences.isKey("local_date") ||
               preferences.remove("local_date"))
            : preferences.putString("local_date", state.localDate.c_str()) !=
                  0;
    preferences.end();
    return totalSaved != 0 && dailySaved != 0 && dateSaved;
}

RuntimeStatus currentRuntimeStatus() {
    portENTER_CRITICAL(&runtimeStatusMux);
    const RuntimeStatus snapshot = runtimeStatus;
    portEXIT_CRITICAL(&runtimeStatusMux);
    return snapshot;
}

void updateRuntimeStatus(const Measurement& measurement, bool leakAlertActive,
                         const PressureReading& pressure) {
    portENTER_CRITICAL(&runtimeStatusMux);
    runtimeStatus.flowRateLitersPerMinute =
        measurement.flowRateLitersPerMinute;
    runtimeStatus.todayLiters = measurement.dailyVolumeLiters;
    runtimeStatus.lifetimeLiters = measurement.totalVolumeLiters;
    runtimeStatus.leakAlert = leakAlertActive;
    runtimeStatus.pressurePsi = pressure.pressurePsi;
    runtimeStatus.pressureRawAdc = pressure.rawAdcCounts;
    runtimeStatus.pressureSampled = true;
    runtimeStatus.pressureValid = pressure.valid;
    runtimeStatus.uptimeSeconds = measurement.uptimeSeconds;
    runtimeStatus.bootCount = measurement.bootCount;
    std::memset(runtimeStatus.lastUpdated, 0,
                sizeof(runtimeStatus.lastUpdated));
    if (measurement.timestamp != "unavailable") {
        std::strncpy(runtimeStatus.lastUpdated, measurement.timestamp.c_str(),
                     sizeof(runtimeStatus.lastUpdated) - 1);
    }
    portEXIT_CRITICAL(&runtimeStatusMux);
}

PressureReading samplePressureSensor() {
    std::uint64_t totalRawAdc = 0;
    std::uint64_t totalMilliVolts = 0;
    for (std::uint8_t sample = 0;
         sample < PressureConfig::kSamplesPerReading; ++sample) {
        totalRawAdc += analogReadRaw(HardwarePins::kPressureAdcPin);
        totalMilliVolts += analogReadMilliVolts(HardwarePins::kPressureAdcPin);
    }
    const double averageRawAdc =
        static_cast<double>(totalRawAdc) / PressureConfig::kSamplesPerReading;
    const double averageMilliVolts =
        static_cast<double>(totalMilliVolts) / PressureConfig::kSamplesPerReading;
    const PressureReading reading =
        pressureFromAdcRawCounts(averageRawAdc);
    Serial.printf(
        "Pressure ADC GPIO%d: raw_avg=%.9f/4095 adc_avg=%.9fmV "
        "sensor=%.9fV pressure=%.12fPSI valid=%s\n",
        HardwarePins::kPressureAdcPin,
        averageRawAdc, averageMilliVolts, reading.sensorVoltage,
        reading.pressurePsi, reading.valid ? "yes" : "no");
    return reading;
}

void monitorTask(void*) {
    MonitorSettings settings = monitorContext.settings;
    FlowMonitor monitor(settings, monitorContext.initialState);
    LeakDetector leakDetector(settings);
    PulseCounter& pulseCounter = esp32PulseCounter();
    Clock& clock = esp32Clock();
    bool leakAlertActive = false;
    std::uint64_t lastPersistedUptime = 0;
    std::string lastPersistAttemptDate = monitor.state().localDate;
    TickType_t lastWake = xTaskGetTickCount();
    bool firstCycle = true;

    for (;;) {
        if (!firstCycle) {
            vTaskDelayUntil(
                &lastWake,
                pdMS_TO_TICKS(settings.sampleIntervalSeconds * 1000U));
        }
        firstCycle = false;
        const std::uint64_t uptimeSeconds = clock.uptimeSeconds();
        const auto utcTimeSeconds = clock.utcTimeSeconds();
        const std::uint64_t pulseCount = pulseCounter.takePulseCount();
        if (pulseCount != 0) {
            flowPulseObserved.store(true, std::memory_order_release);
        }
        Measurement measurement = monitor.recordSample(
            pulseCount, settings.sampleIntervalSeconds, utcTimeSeconds,
            uptimeSeconds,
            wifiConnected.load(std::memory_order_acquire),
            sensorReady.load(std::memory_order_relaxed)
                ? std::string{}
                : pulseCounter.lastError());
        const PressureReading pressure = samplePressureSensor();
        if (!pressure.valid) {
            if (!measurement.sensorError.empty()) {
                measurement.sensorError += "; ";
            }
            measurement.sensorError +=
                "pressure sensor voltage is outside the 0.5-4.5 V range";
            Serial.printf(
                "Pressure sensor fault: measured %.3f V after divider correction\n",
                pressure.sensorVoltage);
        }
        measurement.bootCount = monitor.state().bootCount;

        const std::uint64_t intervalStart =
            uptimeSeconds > settings.sampleIntervalSeconds
                ? uptimeSeconds - settings.sampleIntervalSeconds
                : 0;
        const LeakEvent leakEvent = leakDetector.update(
            measurement.flowRateLitersPerMinute, intervalStart, uptimeSeconds);
        if (leakEvent == LeakEvent::Started) {
            measurement.leakEvent = "start";
            leakAlertActive = true;
            Serial.println("Leak alert started");
            if (ntfyQueue == nullptr ||
                xQueueSend(ntfyQueue, &leakEvent, 0) != pdTRUE) {
                Serial.println(
                    "ntfy: leak alert could not be queued for delivery");
            }
        } else if (leakEvent == LeakEvent::Ended) {
            measurement.leakEvent = "end";
            leakAlertActive = false;
            Serial.println("Leak alert ended");
        }
        updateRuntimeStatus(measurement, leakAlertActive, pressure);
        const String statusJson = dashboardStatusJson();
        Serial.printf("WATER_STATUS_JSON:%s\n", statusJson.c_str());

        const QueuedMeasurement queued = queuedMeasurement(measurement);
        if (storageQueue == nullptr ||
            xQueueSend(storageQueue, &queued, 0) != pdTRUE) {
            sdMounted.store(false, std::memory_order_relaxed);
            sdLoggingDegraded.store(true, std::memory_order_relaxed);
            Serial.println(
                "SD log queue full; sample dropped while monitoring continues");
        }

        const bool dateChanged =
            monitor.state().localDate != lastPersistAttemptDate;
        if (uptimeSeconds - lastPersistedUptime >= 60 || dateChanged) {
            const bool saved = savePersistedState(monitor.state());
            lastPersistedUptime = uptimeSeconds;
            lastPersistAttemptDate = monitor.state().localDate;
            if (!saved) {
                Serial.println("NVS monitor state save failed");
            }
        }
    }
}

void storageTask(void*) {
    Storage& storage = esp32Storage();
    bool mounted = false;
    bool firstVerifiedWriteReported = false;
    std::uint32_t nextMountAttempt = millis();
    for (;;) {
        const std::uint32_t now = millis();
        if (!mounted &&
            static_cast<std::int32_t>(now - nextMountAttempt) >= 0) {
            if (xSemaphoreTake(sdAccessMutex, portMAX_DELAY) == pdTRUE) {
                mounted = storage.begin();
                xSemaphoreGive(sdAccessMutex);
            }
            sdMounted.store(mounted, std::memory_order_relaxed);
            if (mounted) {
                Serial.println("SD card mounted; measurement logging enabled");
            } else {
                Serial.print("SD card unavailable: ");
                Serial.println(storage.lastError().c_str());
            }
            nextMountAttempt = now + 30000U;
        }

        if (!mounted) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        QueuedMeasurement queued{};
        if (xQueueReceive(storageQueue, &queued,
                          pdMS_TO_TICKS(500)) != pdTRUE) {
            continue;
        }
        const Measurement measurement = measurementFromQueue(queued);
        bool appendSucceeded = false;
        if (xSemaphoreTake(sdAccessMutex, portMAX_DELAY) == pdTRUE) {
            appendSucceeded =
                storage.append(measurement) && storage.flush();
            xSemaphoreGive(sdAccessMutex);
        }
        if (!appendSucceeded) {
            mounted = false;
            sdMounted.store(false, std::memory_order_relaxed);
            sdLoggingDegraded.store(true, std::memory_order_relaxed);
            Serial.print("SD logging failed; monitoring continues: ");
            Serial.println(storage.lastError().c_str());
            nextMountAttempt = millis() + 30000U;
        } else {
            sdMounted.store(true, std::memory_order_relaxed);
            if (!firstVerifiedWriteReported) {
                firstVerifiedWriteReported = true;
                Serial.printf(
                    "SD write and read-back verified: water_%s.csv\n",
                    measurement.clockAvailable && !measurement.localDate.empty()
                        ? measurement.localDate.c_str()
                        : "uptime");
            }
        }
    }
}

bool waitForNtfyReadiness(std::uint32_t timeoutMs) {
    const std::uint32_t startedAt = millis();
    constexpr std::time_t kValidClockEpoch = 1700000000;
    while (millis() - startedAt < timeoutMs) {
        if (wifiConnected.load(std::memory_order_acquire) &&
            std::time(nullptr) >= kValidClockEpoch) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return false;
}

bool publishNtfyNotification(const NtfyNotification& notification,
                            int& responseCode) {
    WiFiClientSecure secureClient;
    secureClient.setCACert(kNtfyRootCa);
    secureClient.setHandshakeTimeout(5);
    secureClient.setTimeout(5000);

    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(8000);
    if (!http.begin(secureClient, String(notification.url.c_str()))) {
        responseCode = -1;
        return false;
    }
    http.addHeader("Content-Type", "text/plain; charset=utf-8");
    http.addHeader("Title", notification.title.c_str());
    http.addHeader("Priority", "high");
    http.addHeader("Tags", "warning,droplet");
    responseCode = http.POST(notification.body.c_str());
    http.end();
    return responseCode >= 200 && responseCode < 300;
}

void ntfyTask(void*) {
    for (;;) {
        LeakEvent event = LeakEvent::None;
        if (ntfyQueue == nullptr ||
            xQueueReceive(ntfyQueue, &event, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        const auto notification =
            ntfyNotificationForLeakEvent(WATER_NTFY_TOPIC, event);
        if (!notification.has_value()) {
            continue;
        }
        if (!waitForNtfyReadiness(120000)) {
            Serial.println(
                "ntfy: network or synchronized clock unavailable; alert not sent");
            continue;
        }

        bool published = false;
        int responseCode = -1;
        for (std::uint8_t attempt = 0; attempt < 3; ++attempt) {
            if (!wifiConnected.load(std::memory_order_acquire)) {
                responseCode = -2;
            } else {
                published =
                    publishNtfyNotification(*notification, responseCode);
            }
            if (published || (responseCode > 0 && responseCode < 500)) {
                break;
            }
            if (attempt < 2) {
                vTaskDelay(pdMS_TO_TICKS(1000U << attempt));
            }
        }
        if (published) {
            Serial.printf("ntfy: leak notification delivered (HTTP %d)\n",
                          responseCode);
        } else {
            Serial.printf("ntfy: leak notification failed (HTTP %d)\n",
                          responseCode);
        }
    }
}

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

void disableDashboardCaching() {
    webServer.sendHeader(
        "Cache-Control", "no-store, no-cache, must-revalidate, max-age=0");
    webServer.sendHeader("Pragma", "no-cache");
    webServer.sendHeader("Expires", "0");
}

class SdAccessGuard {
public:
    SdAccessGuard()
        : locked_(sdAccessMutex != nullptr &&
                  xSemaphoreTake(sdAccessMutex, pdMS_TO_TICKS(5000)) ==
                      pdTRUE) {}

    ~SdAccessGuard() {
        if (locked_) {
            xSemaphoreGive(sdAccessMutex);
        }
    }

    bool locked() const { return locked_; }

private:
    bool locked_;
};

bool requireStorageApiToken() {
    if (WATER_STORAGE_API_TOKEN[0] == '\0') {
        webServer.send(503, "application/json",
                       "{\"error\":\"storage API is disabled\"}");
        return false;
    }
    if (!validStorageApiToken(WATER_STORAGE_API_TOKEN,
                              webServer.header("X-Storage-Token").c_str())) {
        webServer.send(401, "application/json",
                       "{\"error\":\"storage API authorization required\"}");
        return false;
    }
    return true;
}

String dashboardStatusJson() {
    const bool mounted = sdMounted.load(std::memory_order_relaxed);
    const bool degraded = sdLoggingDegraded.load(std::memory_order_relaxed);
    const RuntimeStatus status = currentRuntimeStatus();
    String body = "{\"flow_rate_lpm\":";
    body += String(status.flowRateLitersPerMinute, 9);
    body += ",\"today_liters\":";
    body += String(status.todayLiters, 9);
    body += ",\"lifetime_liters\":";
    body += String(status.lifetimeLiters, 9);
    body += ",\"leak_alert\":";
    body += status.leakAlert ? "true" : "false";
    body += ",\"pressure_psi\":";
    body += status.pressureSampled && status.pressureValid
                ? String(status.pressurePsi, 9)
                : "null";
    body += ",\"pressure_adc_raw\":";
    body += status.pressureSampled ? String(status.pressureRawAdc, 3) : "null";
    body += ",\"pressure_status\":\"";
    body += !status.pressureSampled
                ? "initializing"
                : status.pressureValid ? "normal" : "fault";
    body += "\",\"pressure_error\":\"";
    body += status.pressureSampled && !status.pressureValid
                ? "Check sensor power, signal, and divider wiring."
                : "An in-range voltage does not confirm a pressure sensor is connected.";
    body += "\",\"uptime_seconds\":";
    body += String(static_cast<unsigned long long>(status.uptimeSeconds));
    body += ",\"boot_count\":";
    body += String(static_cast<unsigned long long>(status.bootCount));
    body += ",\"firmware_version\":\"" WATER_FIRMWARE_VERSION
            "\",\"wifi_status\":\"";
    body += wifiPublicStatusText(wifiStatus.load(std::memory_order_relaxed));
    const FlowSensorStatus flowStatus = flowSensorStatus(
        sensorReady.load(std::memory_order_relaxed),
        flowPulseObserved.load(std::memory_order_relaxed));
    body += "\",\"sensor_status\":\"";
    body += flowStatus == FlowSensorStatus::Unavailable
                ? "unavailable"
                : flowStatus == FlowSensorStatus::NotDetected ? "not_detected"
                                                               : "detected";
    body += "\",\"sensor_error\":\"";
    body += flowStatus == FlowSensorStatus::Unavailable
                ? "Flow input could not be initialized; check GPIO10 wiring."
                : flowStatus == FlowSensorStatus::NotDetected
                      ? "No flow pulses detected yet; run water to verify the sensor."
                      : "";
    body += "\",\"sd_status\":\"";
    body += mounted ? (degraded ? "degraded" : "mounted") : "unavailable";
    body += "\",\"sd_message\":\"";
    body += mounted
                ? (degraded ? "Some samples may not have been logged."
                            : "Measurement logging is active.")
                : "";
    body += "\",\"sd_error\":\"";
    body += mounted
                ? (degraded ? "Check card status and local serial logs." : "")
                : "Check card seating, power, and FAT format.";
    body += "\",\"last_updated\":\"";
    body += status.lastUpdated;
    body += "\"}";
    return body;
}

void setupDashboardRoutes() {
    const char* requestHeaders[] = {"X-Storage-Token"};
    webServer.collectHeaders(requestHeaders, 1);
    webServer.on("/", HTTP_GET, [] {
        disableDashboardCaching();
        webServer.send(200, "text/html; charset=utf-8", dashboardIndexHtml());
    });
    webServer.on("/chart.js", HTTP_GET, [] {
        disableDashboardCaching();
        webServer.send(200, "application/javascript; charset=utf-8",
                       dashboardChartJs());
    });
    webServer.on("/api/status", HTTP_GET, [] {
        disableDashboardCaching();
        webServer.send(200, "application/json", dashboardStatusJson());
    });
    webServer.on("/api/history", HTTP_GET, [] {
        disableDashboardCaching();
        if (webServer.args() != 1 || webServer.argName(0) != "range" ||
            (webServer.arg(0) != "1m" && webServer.arg(0) != "1h" &&
             webServer.arg(0) != "24h" && webServer.arg(0) != "14d")) {
            sendBadRequest("range must be 1m, 1h, 24h, or 14d");
            return;
        }
        if (!sdMounted.load(std::memory_order_relaxed)) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD history is unavailable\"}");
            return;
        }
        SdAccessGuard guard;
        if (!guard.locked()) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD storage is busy; retry\"}");
            return;
        }
        try {
            SdCsvApi api(esp32CsvStore());
            const RuntimeStatus status = currentRuntimeStatus();
            webServer.send(
                200, "application/json",
                String(api.historyJson(webServer.arg(0).c_str(),
                                       status.lastUpdated)
                          .c_str()));
        } catch (const std::exception& error) {
            Serial.printf("SD history request failed: %s\n", error.what());
            webServer.send(500, "application/json",
                           "{\"error\":\"could not read SD history\"}");
        }
    });
    webServer.on("/api/day", HTTP_GET, [] {
        if (webServer.args() != 1 || webServer.argName(0) != "date" ||
            !validDate(webServer.arg(0))) {
            sendBadRequest("date must be a valid YYYY-MM-DD date");
            return;
        }
        if (!requireStorageApiToken()) {
            return;
        }
        if (!sdMounted.load(std::memory_order_relaxed)) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD history is unavailable\"}");
            return;
        }
        SdAccessGuard guard;
        if (!guard.locked()) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD storage is busy; retry\"}");
            return;
        }
        try {
            SdCsvApi api(esp32CsvStore());
            webServer.send(
                200, "application/json",
                String(api.dayJson(webServer.arg(0).c_str()).c_str()));
        } catch (const std::exception& error) {
            Serial.printf("SD day request failed: %s\n", error.what());
            webServer.send(500, "application/json",
                           "{\"error\":\"could not read SD daily log\"}");
        }
    });
    webServer.on("/api/export", HTTP_GET, [] {
        if (webServer.args() != 1 || webServer.argName(0) != "date" ||
            !validDate(webServer.arg(0))) {
            sendBadRequest("date must be a valid YYYY-MM-DD date");
            return;
        }
        if (!requireStorageApiToken()) {
            return;
        }
        if (!sdMounted.load(std::memory_order_relaxed)) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD export is unavailable\"}");
            return;
        }
        SdAccessGuard guard;
        if (!guard.locked()) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD storage is busy; retry\"}");
            return;
        }
        try {
            SdCsvApi api(esp32CsvStore());
            const std::string date = webServer.arg(0).c_str();
            const std::string contents = api.exportCsv(date);
            webServer.sendHeader(
                "Content-Disposition",
                String("attachment; filename=water_") + date.c_str() +
                    ".csv");
            webServer.send(200, "text/csv; charset=utf-8",
                           String(contents.c_str()));
        } catch (const std::invalid_argument& error) {
            sendBadRequest(error.what());
        } catch (const std::exception& error) {
            Serial.printf("SD export failed: %s\n", error.what());
            webServer.send(500, "application/json",
                           "{\"error\":\"could not export SD daily log\"}");
        }
    });
    webServer.on("/api/import", HTTP_POST, [] {
        if (!requireStorageApiToken()) {
            return;
        }
        if (webServer.args() != 2 || !webServer.hasArg("date") ||
            !webServer.hasArg("plain") ||
            !validDate(webServer.arg("date"))) {
            sendBadRequest("provide date=YYYY-MM-DD and a CSV request body");
            return;
        }
        const String body = webServer.arg("plain");
        if (body.length() > SdCsvApi::kMaxImportBytes) {
            webServer.send(413, "application/json",
                           "{\"error\":\"CSV import exceeds 32 KiB\"}");
            return;
        }
        if (!sdMounted.load(std::memory_order_relaxed)) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD import is unavailable\"}");
            return;
        }
        SdAccessGuard guard;
        if (!guard.locked()) {
            webServer.send(503, "application/json",
                           "{\"error\":\"SD storage is busy; retry\"}");
            return;
        }
        try {
            SdCsvApi api(esp32CsvStore());
            api.importCsv(webServer.arg("date").c_str(), body.c_str());
            webServer.send(201, "application/json",
                           "{\"status\":\"imported\"}");
        } catch (const std::invalid_argument& error) {
            sendBadRequest(error.what());
        } catch (const std::exception& error) {
            Serial.printf("SD import failed: %s\n", error.what());
            webServer.send(500, "application/json",
                           "{\"error\":\"could not import SD daily log\"}");
        }
    });
    webServer.onNotFound([] {
        if (webServer.uri().startsWith("/api/")) {
            webServer.send(404, "application/json", "{\"error\":\"not found\"}");
        } else {
            webServer.send(404, "text/plain", "Not found");
        }
    });
}

bool startDashboardAccessPoint() {
    String macSuffix = WiFi.softAPmacAddress();
    macSuffix.replace(":", "");
    macSuffix = macSuffix.substring(macSuffix.length() - 6);
    String apSsid = "WaterMonitor-";
    apSsid += macSuffix;
    char apPassword[17];
    std::snprintf(apPassword, sizeof(apPassword), "%08lX%08lX",
                  static_cast<unsigned long>(esp_random()),
                  static_cast<unsigned long>(esp_random()));
    const IPAddress apIp(192, 168, 4, 1);
    if (!WiFi.softAPConfig(apIp, apIp, IPAddress(255, 255, 255, 0))) {
        return false;
    }
    if (!WiFi.softAP(apSsid.c_str(), apPassword, 6, false, 4)) {
        return false;
    }

    Serial.print("Dashboard hotspot: ");
    Serial.println(WiFi.softAPSSID());
    Serial.print("Dashboard hotspot password: ");
    Serial.println(apPassword);
    Serial.print("Dashboard hotspot URL: http://");
    Serial.print(WiFi.softAPIP());
    Serial.println("/");
    Serial.printf("Wi-Fi mode: %u\n", static_cast<unsigned>(WiFi.getMode()));
    return true;
}

void startWifiAttempt(WifiNetwork target, WifiFailover& failover) {
    currentWifiNetwork.store(target, std::memory_order_relaxed);
    wifiConnected.store(false, std::memory_order_release);
    wifiAttemptFailed.store(false, std::memory_order_release);
    lastDisconnectReason.store(0, std::memory_order_relaxed);
    const char* ssid = target == WifiNetwork::Primary
                           ? WATER_WIFI_SSID
                           : WATER_WIFI_BACKUP_SSID;
    const char* password = target == WifiNetwork::Primary
                               ? WATER_WIFI_PASSWORD
                               : WATER_WIFI_BACKUP_PASSWORD;
    const char* network = target == WifiNetwork::Primary ? "primary" : "backup";

    Serial.printf("Wi-Fi: attempting %s profile\n", network);
    if (ssid[0] == '\0') {
        Serial.printf("Wi-Fi: %s SSID is not configured\n", network);
        wifiAttemptFailed.store(false, std::memory_order_release);
        failover.failAttempt(millis());
        return;
    }

    WiFi.disconnect(false, true);
    const wl_status_t beginStatus = WiFi.begin(ssid, password);
    lastDisconnectReason.store(0, std::memory_order_relaxed);
    wifiAttemptFailed.store(false, std::memory_order_release);
    if (beginStatus == WL_CONNECT_FAILED) {
        Serial.printf("Wi-Fi: %s profile begin failed\n", network);
        wifiAttemptFailed.store(true, std::memory_order_release);
    }
}

void networkTask(void*) {
    WiFi.persistent(false);
    // The application failover loop reconnects and chooses primary/backup profiles.
    WiFi.setAutoReconnect(false);
    WiFi.onEvent([](arduino_event_id_t event, arduino_event_info_t info) {
        if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
            const WifiNetwork target =
                currentWifiNetwork.load(std::memory_order_relaxed);
            Serial.printf("Wi-Fi: associated with %s profile\n",
                          target == WifiNetwork::Primary ? "primary" : "backup");
        } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            wifiConnected.store(true, std::memory_order_release);
            wifiAttemptFailed.store(false, std::memory_order_release);
            Serial.print("Wi-Fi: got IP ");
            Serial.println(IPAddress(info.got_ip.ip_info.ip.addr));
        } else if (event == ARDUINO_EVENT_WIFI_STA_LOST_IP) {
            wifiConnected.store(false, std::memory_order_release);
            wifiAttemptFailed.store(true, std::memory_order_release);
            Serial.println("Wi-Fi: lost IP");
        } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            const auto reason = info.wifi_sta_disconnected.reason;
            wifiConnected.store(false, std::memory_order_release);
            lastDisconnectReason.store(reason, std::memory_order_relaxed);
            wifiAttemptFailed.store(true, std::memory_order_release);
            Serial.printf("Wi-Fi: disconnected, reason=%u\n",
                          static_cast<unsigned>(reason));
        } else if (event == ARDUINO_EVENT_WIFI_AP_START) {
            Serial.println("Dashboard hotspot radio started");
        } else if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
            Serial.println("Dashboard hotspot client connected");
        }
    });
    WiFi.mode(WIFI_STA);
    if (!WiFi.setTxPower(WIFI_POWER_8_5dBm)) {
        Serial.println("Wi-Fi: could not set requested transmit power");
    }
    setupDashboardRoutes();
    webServer.begin();
    WifiFailover failover;
    bool accessPointFallbackAttempted = false;
    bool accessPointFallback = false;
    bool timeSyncStarted = false;
    for (;;) {
        const bool connected =
            wifiConnected.load(std::memory_order_acquire);
        const std::uint32_t now = millis();
        if (connected && accessPointFallback) {
            WiFi.softAPdisconnect(false);
            WiFi.mode(WIFI_STA);
            accessPointFallback = false;
            accessPointFallbackAttempted = false;
            Serial.println("Wi-Fi: dashboard hotspot stopped after reconnect");
        }
        if (!connected && mdnsStarted) {
            MDNS.end();
            mdnsStarted = false;
        }
        if (!connected && !accessPointFallbackAttempted &&
            failover.initialProfilesExhausted()) {
            accessPointFallbackAttempted = true;
            Serial.println(
                "Wi-Fi: both profiles exhausted; retry round paused");
            if (WiFi.mode(WIFI_AP_STA)) {
                accessPointFallback = startDashboardAccessPoint();
            }
            if (!accessPointFallback) {
                Serial.println("Dashboard hotspot could not be started");
            }
        }

        const bool attemptFailed =
            wifiAttemptFailed.exchange(false, std::memory_order_acq_rel);
        const bool timedOut = !connected && failover.attemptTimedOut(now);
        if (!connected && (attemptFailed || timedOut)) {
            Serial.printf("Wi-Fi: attempt failed, reason=%u%s\n",
                          static_cast<unsigned>(
                              lastDisconnectReason.load(
                                  std::memory_order_relaxed)),
                          timedOut ? " (timeout)" : "");
        }
        const auto attempt = failover.poll(now, connected, attemptFailed);
        wifiStatus.store(failover.status(connected),
                         std::memory_order_relaxed);
        if (attempt.has_value()) {
            startWifiAttempt(*attempt, failover);
            wifiStatus.store(failover.status(false),
                             std::memory_order_relaxed);
        }

        webServer.handleClient();
        if (wifiConnected.load(std::memory_order_acquire) && !timeSyncStarted) {
            configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
            timeSyncStarted = true;
        }
        if (wifiConnected.load(std::memory_order_acquire) && !mdnsStarted) {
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
        wifiStatus.store(
            failover.status(wifiConnected.load(std::memory_order_acquire)),
            std::memory_order_relaxed);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
}  // namespace

void setup() {
    Serial.begin(115200);
    Serial.println("ESP32-C3 water monitor starting (hardware UNVERIFIED)");
    analogReadResolution(12);
    analogSetPinAttenuation(HardwarePins::kPressureAdcPin, ADC_11db);
    try {
        monitorContext.settings =
            esp32SettingsStore().load(monitorContext.settings);
    } catch (const std::exception& error) {
        Serial.print("Stored settings unavailable; using defaults: ");
        Serial.println(error.what());
    }
    // Keep the live sampling cadence fixed even if NVS has an older value.
    monitorContext.settings.sampleIntervalSeconds =
        MonitorConfig::kSampleIntervalSeconds;
    monitorContext.settings.validate();
    monitorContext.initialState = loadPersistedState();
    PulseCounter& pulseCounter = esp32PulseCounter();
    const bool flowInputReady =
        pulseCounter.begin(monitorContext.settings.minimumPulseWidthMicros);
    sensorReady.store(flowInputReady, std::memory_order_relaxed);
    if (!flowInputReady) {
        Serial.print("Flow sensor input unavailable: ");
        Serial.println(pulseCounter.lastError().c_str());
    }

    const bool networkStarted =
        xTaskCreate(networkTask, "water-web", 6144, nullptr, 1, nullptr) ==
        pdPASS;
    if (!networkStarted) {
        Serial.println("Dashboard network task could not start");
    }
    if (WATER_NTFY_TOPIC[0] == '\0') {
        Serial.println("ntfy disabled; configure WATER_NTFY_TOPIC locally");
    } else if (!validNtfyTopic(WATER_NTFY_TOPIC)) {
        Serial.println("ntfy disabled; topic must be 1-64 letters, numbers, - or _");
    } else {
        ntfyQueue = xQueueCreate(4, sizeof(LeakEvent));
        const bool ntfyStarted =
            ntfyQueue != nullptr &&
            xTaskCreate(ntfyTask, "water-ntfy", 12288, nullptr, 1, nullptr) ==
                pdPASS;
        if (!ntfyStarted) {
            if (ntfyQueue != nullptr) {
                vQueueDelete(ntfyQueue);
                ntfyQueue = nullptr;
            }
            Serial.println("ntfy notification task could not start");
        } else {
            Serial.println("ntfy leak notifications enabled");
        }
    }
    const bool monitorStarted =
        xTaskCreate(monitorTask, "water-monitor", 8192, nullptr, 1, nullptr) ==
        pdPASS;
    if (!monitorStarted) {
        Serial.println("Flow monitoring task could not start");
    }
    sdAccessMutex = xSemaphoreCreateMutex();
    storageQueue = sdAccessMutex != nullptr
                       ? xQueueCreate(12, sizeof(QueuedMeasurement))
                       : nullptr;
    const bool storageStarted =
        storageQueue != nullptr &&
        xTaskCreate(storageTask, "water-storage", 6144, nullptr, 1, nullptr) ==
            pdPASS;
    if (!storageStarted) {
        sdLoggingDegraded.store(true, std::memory_order_relaxed);
        Serial.println("SD storage task could not start; monitoring continues");
    }
}

void loop() { taskYIELD(); }

#else

#include "config.h"
#include "file_settings_store.h"
#include "flow_monitor.h"
#include "simulator.h"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iostream>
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

SimulatorConfig parseArguments(int argc, char** argv) {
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
        } else if (option == "--ntfy-topic") {
            config.ntfyTopic = optionValue(index, argc, argv);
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
        } else {
            throw std::invalid_argument("unknown option: " + option);
        }
    }
    config.settings.validate();
    return config;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const SimulatorConfig config = parseArguments(argc, argv);
        const SimulationResult result = runSimulation(config);

        std::cout << "Samples: " << result.sampleCount << '\n'
                  << "Simulated flow range (L/min): "
                  << result.minimumFlowRateLitersPerMinute << " - "
                  << result.maximumFlowRateLitersPerMinute << '\n'
                  << "Lifetime volume (L): " << result.finalState.totalVolumeLiters
                  << '\n'
                  << "Daily volume (L): " << result.finalState.dailyVolumeLiters
                  << '\n'
                  << "Simulated ntfy requests (not sent): "
                  << result.ntfyNotifications.size() << '\n';
        for (const auto& notification : result.ntfyNotifications) {
            std::cout << "  POST " << notification.url << '\n'
                      << "  Title: " << notification.title << '\n'
                      << "  Message: " << notification.body << '\n';
        }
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
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        printUsage(std::cerr);
        return 1;
    }
}

#endif