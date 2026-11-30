#include "csv_logger.h"

#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace {
const char* kCsvHeader =
    "timestamp,flow_rate_l_per_min,total_volume_l,daily_volume_l,"
    "daily_change_l,pulse_count,uptime_seconds,wifi_connected,"
    "sensor_error,storage_error,boot_count,leak_event\n";

std::string escapeCsv(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) {
        return value;
    }
    std::string escaped = "\"";
    for (char character : value) {
        if (character == '"') {
            escaped += "\"\"";
        } else {
            escaped += character;
        }
    }
    escaped += '"';
    return escaped;
}

std::string formatRow(const Measurement& measurement) {
    std::ostringstream row;
    row.imbue(std::locale::classic());
    row << std::fixed << std::setprecision(6)
        << escapeCsv(measurement.timestamp) << ','
        << measurement.flowRateLitersPerMinute << ','
        << measurement.totalVolumeLiters << ','
        << measurement.dailyVolumeLiters << ','
        << measurement.dailyChangeLiters << ',' << measurement.pulseCount << ','
        << measurement.uptimeSeconds << ','
        << (measurement.wifiConnected ? "true" : "false") << ','
        << escapeCsv(measurement.sensorError) << ','
        << escapeCsv(measurement.storageError) << ','
        << measurement.bootCount << ','
        << escapeCsv(measurement.leakEvent) << '\n';
    return row.str();
}
}  // namespace

CsvLogger::CsvLogger(std::filesystem::path outputDirectory,
                     std::size_t flushEveryRows)
    : outputDirectory_(std::move(outputDirectory)),
      flushEveryRows_(flushEveryRows) {
    if (flushEveryRows_ == 0) {
        throw std::invalid_argument("CSV flush interval must be greater than zero");
    }
    std::error_code error;
    std::filesystem::create_directories(outputDirectory_, error);
    if (error) {
        throw std::runtime_error("cannot create CSV output directory: " +
                                 error.message());
    }
}

LogResult CsvLogger::append(const Measurement& measurement) {
    if (!failure_.empty()) {
        return {false, failure_};
    }
    const std::string fileDate =
        measurement.clockAvailable && !measurement.localDate.empty()
            ? measurement.localDate
            : "uptime";
    pendingRows_.push_back(
        {outputDirectory_ / ("water_" + fileDate + ".csv"),
         formatRow(measurement)});
    if (pendingRows_.size() >= flushEveryRows_) {
        return flush();
    }
    return {};
}

LogResult CsvLogger::flush() {
    if (!failure_.empty()) {
        return {false, failure_};
    }
    std::size_t first = 0;
    while (first < pendingRows_.size()) {
        std::size_t last = first + 1;
        while (last < pendingRows_.size() &&
               pendingRows_[last].file == pendingRows_[first].file) {
            ++last;
        }

        const std::filesystem::path& filePath = pendingRows_[first].file;
        std::error_code fileError;
        const bool fileExists = std::filesystem::exists(filePath, fileError);
        if (fileError) {
            failure_ = "cannot inspect CSV file: " + fileError.message();
            return {false, failure_};
        }
        const bool writeHeader =
            !fileExists || std::filesystem::file_size(filePath, fileError) == 0;
        if (fileError) {
            failure_ = "cannot inspect CSV file size: " + fileError.message();
            return {false, failure_};
        }

        std::ofstream output(filePath, std::ios::out | std::ios::app);
        if (!output) {
            failure_ = "cannot open CSV file for append: " + filePath.string();
            return {false, failure_};
        }
        if (writeHeader) {
            output << kCsvHeader;
        }
        for (std::size_t row = first; row < last; ++row) {
            output << pendingRows_[row].csv;
        }
        output.flush();
        if (!output) {
            failure_ = "failed while writing CSV file: " + filePath.string();
            return {false, failure_};
        }
        first = last;
    }
    pendingRows_.clear();
    return {};
}
