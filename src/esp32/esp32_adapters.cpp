#if !defined(ARDUINO_ARCH_ESP32)
#error "ESP32 adapters must only be compiled for an ESP32 Arduino target"
#endif

#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <esp_timer.h>
#include <ctime>

#include "config.h"
#include "csv_format.h"
#include "hardware_interfaces.h"
#include "pulse_width_filter.h"
#include "sd_csv_api.h"
#include "settings_store.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace {
constexpr std::uint32_t kSdSpiFrequencyHz = 4000000;

String csvField(const std::string& value) {
    bool quoted = false;
    for (char character : value) {
        if (character == ',' || character == '"') {
            quoted = true;
        }
    }

    String result;
    if (quoted) {
        result += '"';
    }
    for (char character : value) {
        if (character == '\r' || character == '\n') {
            result += ' ';
        } else {
            if (quoted && character == '"') {
                result += '"';
            }
            result += character;
        }
    }
    if (quoted) {
        result += '"';
    }
    return result;
}

String formatMeasurement(const Measurement& measurement) {
    String row;
    row += csvField(measurement.timestamp);
    row += ',';
    row += String(measurement.flowRateLitersPerMinute, 6);
    row += ',';
    row += String(measurement.totalVolumeLiters, 6);
    row += ',';
    row += String(measurement.dailyVolumeLiters, 6);
    row += ',';
    row += String(measurement.dailyChangeLiters, 6);
    row += ',';
    row += String(std::to_string(measurement.pulseCount).c_str());
    row += ',';
    row += String(std::to_string(measurement.uptimeSeconds).c_str());
    row += ',';
    row += measurement.wifiConnected ? "true" : "false";
    row += ',';
    row += csvField(measurement.sensorError);
    row += ',';
    row += csvField(measurement.storageError);
    row += ',';
    row += String(std::to_string(measurement.bootCount).c_str());
    row += ',';
    row += csvField(measurement.leakEvent);
    row += '\n';
    return row;
}

bool validDate(const std::string& date) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') {
        return false;
    }
    for (std::size_t i = 0; i < date.size(); ++i) {
        if (i != 4 && i != 7 && (date[i] < '0' || date[i] > '9')) {
            return false;
        }
    }
    return true;
}

}  // namespace

class Esp32PulseCounter final : public PulseCounter {
public:
    bool begin(std::uint32_t minimumPulseWidthMicros) override {
        if (!started_) {
            minimumPulseWidthMicros_ = minimumPulseWidthMicros;
            pinMode(HardwarePins::kFlowSensorPin, INPUT_PULLUP);
            attachInterruptArg(HardwarePins::kFlowSensorPin, onPulse, this,
                               CHANGE);
            started_ = true;
        }
        error_.clear();
        return true;
    }

    std::uint64_t takePulseCount() override {
        portENTER_CRITICAL(&mux_);
        const std::uint64_t count = pulseCount_;
        pulseCount_ = 0;
        portEXIT_CRITICAL(&mux_);
        return count;
    }

    std::string lastError() const override {
        return error_;
    }

private:
    static void IRAM_ATTR onPulse(void* context) {
        auto* counter = static_cast<Esp32PulseCounter*>(context);
        const bool signalHigh =
            gpio_get_level(static_cast<gpio_num_t>(
                HardwarePins::kFlowSensorPin)) == 1;
        const auto edgeTimeMicros =
            static_cast<std::uint64_t>(esp_timer_get_time());
        portENTER_CRITICAL_ISR(&counter->mux_);
        if (counter->filter_.onEdge(signalHigh, edgeTimeMicros,
                                    counter->minimumPulseWidthMicros_)) {
            ++counter->pulseCount_;
        }
        portEXIT_CRITICAL_ISR(&counter->mux_);
    }

    portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
    std::uint64_t pulseCount_ = 0;
    std::uint32_t minimumPulseWidthMicros_ = 0;
    PulseWidthFilter filter_;
    bool started_ = false;
    std::string error_;
};

class Esp32Clock final : public Clock {
public:
    std::uint64_t uptimeSeconds() const override {
        return static_cast<std::uint64_t>(esp_timer_get_time() / 1000000);
    }

    std::optional<std::int64_t> utcTimeSeconds() const override {
        const std::time_t now = std::time(nullptr);
        const auto timestamp = static_cast<std::int64_t>(now);
        if (timestamp < 1700000000LL || timestamp > 4102444800LL) {
            return std::nullopt;
        }
        return timestamp;
    }
};

class Esp32Storage final : public Storage, public SdCsvRepository {
public:
    bool begin() override {
        if (mounted_) {
            return true;
        }
        SPI.begin(HardwarePins::kSdClockPin, HardwarePins::kSdMisoPin,
                  HardwarePins::kSdMosiPin, HardwarePins::kSdChipSelectPin);
        if (!SD.begin(HardwarePins::kSdChipSelectPin, SPI, kSdSpiFrequencyHz,
                      "/sd", 5, false)) {
            return fail("SD mount failed; automatic formatting is disabled");
        }
        if (SD.cardType() == CARD_NONE) {
            SD.end();
            return fail("no SD card detected");
        }
        mounted_ = true;
        error_.clear();
        return true;
    }

    bool append(const Measurement& measurement) override {
        if (!mounted_) {
            return fail("SD storage is not mounted");
        }
        if (!std::isfinite(measurement.flowRateLitersPerMinute) ||
            !std::isfinite(measurement.totalVolumeLiters) ||
            !std::isfinite(measurement.dailyVolumeLiters) ||
            !std::isfinite(measurement.dailyChangeLiters) ||
            measurement.flowRateLitersPerMinute < 0.0 ||
            measurement.totalVolumeLiters < 0.0 ||
            measurement.dailyVolumeLiters < 0.0 ||
            measurement.dailyChangeLiters < 0.0) {
            return fail("cannot write invalid measurement values to SD");
        }

        if (measurement.clockAvailable && !measurement.localDate.empty() &&
            !validDate(measurement.localDate)) {
            return fail("cannot write SD log with an invalid date");
        }
        const std::string date =
            measurement.clockAvailable && !measurement.localDate.empty()
                ? measurement.localDate
                : "uptime";
        const std::string path = "/water_" + date + ".csv";
        std::size_t originalSize = 0;
        bool writeHeader = false;
        bool separateIncompleteRecord = false;
        if (SD.exists(path.c_str())) {
            if (!inspectExistingFile(path, originalSize,
                                     separateIncompleteRecord)) {
                return false;
            }
            writeHeader = originalSize == 0;
        } else {
            writeHeader = true;
        }

        const String row = formatMeasurement(measurement);
        if (row.length() > kMaxCsvRecordBytes) {
            return fail("SD CSV record exceeds the size limit");
        }
        String block;
        if (writeHeader) {
            block += kWaterCsvHeader;
            block += '\n';
        } else if (separateIncompleteRecord) {
            block += '\n';
        }
        block += row;
        const std::size_t blockSize = block.length();
        if (blockSize > kMaxDailyCsvBytes ||
            originalSize > kMaxDailyCsvBytes - blockSize) {
            return fail("SD daily log would exceed the size limit");
        }

        File output = SD.open(path.c_str(), FILE_APPEND);
        if (!output) {
            return fail("cannot open SD daily log for append: " + path, true);
        }
        const std::size_t written = output.write(
            reinterpret_cast<const std::uint8_t*>(block.c_str()), blockSize);
        output.flush();
        const bool outputOpen = static_cast<bool>(output);
        const std::size_t writtenSize = output.size();
        output.close();
        if (written != blockSize) {
            return fail("short write while appending SD daily log: " + path,
                        true);
        }
        if (!outputOpen || writtenSize != originalSize + blockSize) {
            return fail("SD daily log flush failed: " + path, true);
        }
        if (!verifyAppend(path, originalSize, block)) {
            return false;
        }
        error_.clear();
        return true;
    }

    bool flush() override {
        if (!mounted_) {
            return fail("SD storage is not mounted");
        }
        if (!error_.empty()) {
            return false;
        }
        // Each append flushes, closes, and verifies its write before returning.
        return true;
    }

    std::string lastError() const override {
        return error_;
    }

    bool forEachRecord(
        const std::string& date,
        const std::function<void(const SdCsvSample&)>& callback,
        std::string& error) override {
        if (!mounted_) {
            error = "SD storage is not mounted";
            return false;
        }
        const std::string path = dailyPath(date);
        if (!SD.exists(path.c_str())) {
            return true;
        }
        File input = SD.open(path.c_str(), FILE_READ);
        if (!input) {
            error = "cannot open SD daily log";
            return false;
        }
        if (input.size() > kMaxDailyCsvBytes) {
            input.close();
            error = "SD daily log exceeds the size limit";
            return false;
        }

        std::string line;
        bool headerRead = false;
        while (input.available() > 0) {
            const int next = input.read();
            if (next < 0) {
                input.close();
                error = "cannot read SD daily log";
                return false;
            }
            if (next != '\n') {
                if (line.size() >= kMaxCsvRecordBytes) {
                    input.close();
                    error = "SD CSV record exceeds the size limit";
                    return false;
                }
                line += static_cast<char>(next);
                continue;
            }
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (!headerRead) {
                if (line != kWaterCsvHeader) {
                    input.close();
                    error = "SD daily log has an invalid header";
                    return false;
                }
                headerRead = true;
            } else if (!line.empty()) {
                SdCsvSample sample;
                if (parseSdCsvRecord(line, sample)) {
                    callback(sample);
                }
            }
            line.clear();
        }
        input.close();
        if (!headerRead) {
            error = "SD daily log is missing a complete header";
            return false;
        }
        return true;
    }

    bool readDailyCsv(const std::string& date, std::string& contents,
                      std::string& error) override {
        if (!mounted_) {
            error = "SD storage is not mounted";
            return false;
        }
        const std::string path = dailyPath(date);
        File input = SD.open(path.c_str(), FILE_READ);
        if (!input) {
            error = "cannot open SD daily log for export";
            return false;
        }
        const std::size_t size = input.size();
        if (size > SdCsvApi::kMaxExportBytes) {
            input.close();
            error = "daily CSV exceeds the 32 KiB export limit";
            return false;
        }
        contents.assign(size, '\0');
        std::size_t offset = 0;
        while (offset < size) {
            const std::size_t requested =
                std::min<std::size_t>(size - offset, 512);
            const std::size_t received = input.read(
                reinterpret_cast<std::uint8_t*>(&contents[offset]), requested);
            if (received != requested) {
                input.close();
                error = "cannot read complete SD daily log";
                return false;
            }
            offset += received;
        }
        input.close();
        return true;
    }

    bool importDailyCsv(const std::string& date, const std::string& contents,
                        std::string& error) override {
        if (!mounted_) {
            error = "SD storage is not mounted";
            return false;
        }
        const std::string destination = dailyPath(date);
        const std::string temporary = destination + ".import.tmp";
        if (SD.exists(destination.c_str())) {
            error = "daily log already exists; import will not replace it";
            return false;
        }
        if (!writeVerifiedFile(temporary, contents, error)) {
            return false;
        }
        if (!SD.rename(temporary.c_str(), destination.c_str())) {
            error = "could not finalize imported SD daily log";
            return false;
        }
        return true;
    }

    bool writeExportFile(const std::string& contents,
                         std::string& error) override {
        if (!mounted_) {
            error = "SD storage is not mounted";
            return false;
        }
        const std::string finalPath = "/water_export.csv";
        const std::string temporary = finalPath + ".tmp";
        const std::string backup = finalPath + ".bak";
        if (SD.exists(temporary.c_str()) || SD.exists(backup.c_str())) {
            error = "an incomplete SD export requires manual recovery";
            return false;
        }
        if (!writeVerifiedFile(temporary, contents, error)) {
            return false;
        }

        const bool hadPrevious = SD.exists(finalPath.c_str());
        if (hadPrevious && !SD.rename(finalPath.c_str(), backup.c_str())) {
            error = "could not preserve the previous SD export";
            return false;
        }
        if (!SD.rename(temporary.c_str(), finalPath.c_str())) {
            if (hadPrevious && !SD.rename(backup.c_str(), finalPath.c_str())) {
                error = "export failed; previous export remains in backup";
            } else {
                error = "could not finalize SD export";
            }
            return false;
        }
        if (hadPrevious && !SD.remove(backup.c_str())) {
            error = "new SD export is valid; old backup could not be removed";
            return false;
        }
        return true;
    }

private:
    static std::string dailyPath(const std::string& date) {
        return "/water_" + date + ".csv";
    }

    bool writeVerifiedFile(const std::string& path,
                           const std::string& contents,
                           std::string& error) {
        if (contents.empty() || contents.size() > SdCsvApi::kMaxImportBytes) {
            error = "SD transaction content is empty or exceeds 32 KiB";
            return false;
        }
        if (SD.exists(path.c_str())) {
            error = "SD transaction temporary file already exists";
            return false;
        }
        File output = SD.open(path.c_str(), FILE_WRITE);
        if (!output) {
            error = "cannot open SD transaction temporary file";
            return false;
        }
        const std::size_t written = output.write(
            reinterpret_cast<const std::uint8_t*>(contents.data()),
            contents.size());
        output.flush();
        const bool outputOpen = static_cast<bool>(output);
        const std::size_t outputSize = output.size();
        output.close();
        if (written != contents.size() || !outputOpen ||
            outputSize != contents.size()) {
            error = "SD transaction write or flush was incomplete";
            return false;
        }

        File input = SD.open(path.c_str(), FILE_READ);
        if (!input) {
            error = "cannot reopen SD transaction for verification";
            return false;
        }
        std::array<std::uint8_t, 512> buffer{};
        std::size_t offset = 0;
        while (offset < contents.size()) {
            const std::size_t requested =
                std::min(contents.size() - offset, buffer.size());
            const std::size_t received = input.read(buffer.data(), requested);
            if (received != requested ||
                std::memcmp(buffer.data(), contents.data() + offset,
                            requested) != 0) {
                input.close();
                error = "SD transaction read-back verification failed";
                return false;
            }
            offset += received;
        }
        input.close();
        return true;
    }

    bool fail(std::string error, bool storageFailure = false) {
        error_ = std::move(error);
        if (storageFailure && mounted_) {
            SD.end();
            mounted_ = false;
        }
        return false;
    }

    bool inspectExistingFile(const std::string& path, std::size_t& size,
                             bool& separateIncompleteRecord) {
        File input = SD.open(path.c_str(), FILE_READ);
        if (!input) {
            return fail("cannot open existing SD log for validation: " + path,
                        true);
        }
        size = input.size();
        if (size > kMaxDailyCsvBytes) {
            input.close();
            return fail("existing SD daily log exceeds the size limit: " + path);
        }
        if (size == 0) {
            input.close();
            return true;
        }

        String header;
        bool headerTerminated = false;
        while (input.available() > 0 && header.length() <= kMaxCsvRecordBytes) {
            const int next = input.read();
            if (next < 0) {
                input.close();
                return fail("cannot read existing SD log header: " + path,
                            true);
            }
            if (next == '\n') {
                headerTerminated = true;
                break;
            }
            header += static_cast<char>(next);
        }
        if (header.endsWith("\r")) {
            header.remove(header.length() - 1);
        }
        if (!headerTerminated || header != kWaterCsvHeader) {
            input.close();
            return fail("existing SD log has an invalid header: " + path);
        }
        if (!input.seek(size - 1)) {
            input.close();
            return fail("cannot inspect existing SD log tail: " + path, true);
        }
        const int lastByte = input.read();
        input.close();
        if (lastByte < 0) {
            return fail("cannot read existing SD log tail: " + path, true);
        }
        separateIncompleteRecord = lastByte != '\n';
        return true;
    }

    bool verifyAppend(const std::string& path, std::size_t originalSize,
                      const String& expectedBlock) {
        File input = SD.open(path.c_str(), FILE_READ);
        if (!input) {
            return fail("cannot reopen SD log to verify write: " + path, true);
        }
        const std::size_t expectedSize =
            originalSize + static_cast<std::size_t>(expectedBlock.length());
        if (input.size() != expectedSize ||
            !input.seek(originalSize)) {
            input.close();
            return fail("SD log size/position verification failed: " + path,
                        true);
        }
        std::array<std::uint8_t, 128> buffer{};
        std::size_t offset = 0;
        while (offset < expectedBlock.length()) {
            const std::size_t remaining = expectedBlock.length() - offset;
            const std::size_t requested =
                remaining < buffer.size() ? remaining : buffer.size();
            const std::size_t read =
                input.read(buffer.data(), requested);
            if (read != requested ||
                std::memcmp(buffer.data(), expectedBlock.c_str() + offset,
                            requested) != 0) {
                input.close();
                return fail("SD log read-back verification failed: " + path,
                            true);
            }
            offset += read;
        }
        input.close();
        return true;
    }

    bool mounted_ = false;
    std::string error_ = "SD hardware adapter is not initialized";
};

class Esp32TimeSync final : public TimeSync {
public:
    void beginSynchronization() override {
        configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    }

    std::optional<bool> pollSynchronization() override {
        return std::time(nullptr) >= 1700000000;
    }
};

class Esp32SettingsStore final : public SettingsStore {
public:
    MonitorSettings load(const MonitorSettings& defaults) const override {
        defaults.validate();
        Preferences preferences;
        if (!preferences.begin(kNamespace, true)) {
            throw std::runtime_error("cannot open NVS settings for reading");
        }
        const std::size_t storedSize =
            preferences.getBytesLength(kSettingsKey);
        if (storedSize == 0) {
            preferences.end();
            return defaults;
        }
        if (storedSize != sizeof(SettingsRecord)) {
            preferences.end();
            throw std::runtime_error("NVS settings record has an unsupported size");
        }

        SettingsRecord record{};
        const std::size_t bytesRead =
            preferences.getBytes(kSettingsKey, &record, sizeof(record));
        preferences.end();
        if (bytesRead != sizeof(record) || record.magic != kMagic ||
            record.version != kVersion || record.hasFrequencyOffset > 1) {
            throw std::runtime_error("NVS settings record is invalid");
        }

        MonitorSettings settings = defaults;
        settings.pulsesPerLiter = record.pulsesPerLiter;
        settings.frequencyOffsetHz =
            record.hasFrequencyOffset
                ? std::optional<double>(record.frequencyOffsetHz)
                : std::nullopt;
        settings.minimumPulseWidthMicros = record.minimumPulseWidthMicros;
        settings.sampleIntervalSeconds = record.sampleIntervalSeconds;
        settings.localUtcOffsetMinutes = record.localUtcOffsetMinutes;
        settings.leakMinFlowLitersPerMinute =
            record.leakMinFlowLitersPerMinute;
        settings.leakContinuousHours = record.leakContinuousHours;
        settings.leakMaxGapMinutes = record.leakMaxGapMinutes;
        settings.validate();
        return settings;
    }

    void save(const MonitorSettings& settings) const override {
        settings.validate();
        SettingsRecord record{};
        record.magic = kMagic;
        record.version = kVersion;
        record.hasFrequencyOffset =
            settings.frequencyOffsetHz.has_value() ? 1 : 0;
        record.pulsesPerLiter = settings.pulsesPerLiter;
        record.frequencyOffsetHz =
            settings.frequencyOffsetHz.value_or(0.0);
        record.minimumPulseWidthMicros = settings.minimumPulseWidthMicros;
        record.sampleIntervalSeconds = settings.sampleIntervalSeconds;
        record.localUtcOffsetMinutes = settings.localUtcOffsetMinutes;
        record.leakMinFlowLitersPerMinute =
            settings.leakMinFlowLitersPerMinute;
        record.leakContinuousHours = settings.leakContinuousHours;
        record.leakMaxGapMinutes = settings.leakMaxGapMinutes;

        Preferences preferences;
        if (!preferences.begin(kNamespace, false)) {
            throw std::runtime_error("cannot open NVS settings for writing");
        }
        const std::size_t bytesWritten =
            preferences.putBytes(kSettingsKey, &record, sizeof(record));
        preferences.end();
        if (bytesWritten != sizeof(record)) {
            throw std::runtime_error("could not save complete NVS settings");
        }
    }

private:
    struct SettingsRecord {
        std::uint32_t magic;
        std::uint16_t version;
        std::uint8_t hasFrequencyOffset;
        double pulsesPerLiter;
        double frequencyOffsetHz;
        std::uint32_t minimumPulseWidthMicros;
        std::uint32_t sampleIntervalSeconds;
        std::int32_t localUtcOffsetMinutes;
        double leakMinFlowLitersPerMinute;
        double leakContinuousHours;
        double leakMaxGapMinutes;
    };

    static_assert(std::is_trivially_copyable<SettingsRecord>::value,
                  "NVS settings record must be trivially copyable");
    static constexpr const char* kNamespace = "water-settings";
    static constexpr const char* kSettingsKey = "monitor";
    static constexpr std::uint32_t kMagic = 0x574D5347;
    static constexpr std::uint16_t kVersion = 1;
};

namespace {
Esp32Storage& esp32StorageInstance() {
    static Esp32Storage storage;
    return storage;
}
}  // namespace

Storage& esp32Storage() {
    return esp32StorageInstance();
}

SdCsvRepository& esp32CsvStore() {
    return esp32StorageInstance();
}

PulseCounter& esp32PulseCounter() {
    static Esp32PulseCounter counter;
    return counter;
}

Clock& esp32Clock() {
    static Esp32Clock clock;
    return clock;
}

SettingsStore& esp32SettingsStore() {
    static Esp32SettingsStore settingsStore;
    return settingsStore;
}
