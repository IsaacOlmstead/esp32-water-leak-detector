#include "csv_logger.h"

#include "csv_format.h"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace {
std::string escapeCsv(const std::string& value) {
    std::string normalized;
    normalized.reserve(value.size());
    bool needsQuotes = false;
    for (char character : value) {
        if (character == '\r' || character == '\n') {
            normalized += ' ';
            continue;
        }
        if (character == ',' || character == '"') {
            needsQuotes = true;
        }
        normalized += character;
    }
    if (!needsQuotes) {
        return normalized;
    }
    std::string escaped = "\"";
    for (char character : normalized) {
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
    if (!std::isfinite(measurement.flowRateLitersPerMinute) ||
        !std::isfinite(measurement.totalVolumeLiters) ||
        !std::isfinite(measurement.dailyVolumeLiters) ||
        !std::isfinite(measurement.dailyChangeLiters) ||
        measurement.flowRateLitersPerMinute < 0.0 ||
        measurement.totalVolumeLiters < 0.0 ||
        measurement.dailyVolumeLiters < 0.0 ||
        measurement.dailyChangeLiters < 0.0) {
        failure_ = "cannot log invalid measurement values";
        return {false, failure_};
    }
    const std::string fileDate =
        measurement.clockAvailable && !measurement.localDate.empty()
            ? measurement.localDate
            : "uptime";
    bool validFileDate = fileDate == "uptime";
    if (!validFileDate && fileDate.size() == 10 &&
        fileDate.find_first_not_of("0123456789-") == std::string::npos) {
        try {
            (void)parseIso8601Utc(fileDate + "T00:00:00Z");
            validFileDate = true;
        } catch (const std::invalid_argument&) {
        }
    }
    if (!validFileDate) {
        failure_ = "cannot log measurement with an invalid date";
        return {false, failure_};
    }
    std::string csv = formatRow(measurement);
    if (csv.size() > kMaxCsvRecordBytes) {
        failure_ = "CSV record exceeds the size limit";
        return {false, failure_};
    }
    pendingRows_.push_back(
        {outputDirectory_ / ("water_" + fileDate + ".csv"),
         std::move(csv)});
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
        const std::uintmax_t existingSize =
            fileExists ? std::filesystem::file_size(filePath, fileError) : 0;
        if (fileError) {
            failure_ = "cannot inspect CSV file size: " + fileError.message();
            return {false, failure_};
        }
        if (existingSize > kMaxDailyCsvBytes) {
            failure_ = "CSV file exceeds the size limit: " + filePath.string();
            return {false, failure_};
        }

        bool writeHeader = existingSize == 0;
        bool separateIncompleteRecord = false;
        if (existingSize > 0) {
            std::ifstream existing(filePath, std::ios::binary);
            if (!existing) {
                failure_ = "cannot open CSV file for validation: " +
                           filePath.string();
                return {false, failure_};
            }
            std::string header;
            if (!std::getline(existing, header)) {
                failure_ = "cannot read CSV header: " + filePath.string();
            } else {
                if (!header.empty() && header.back() == '\r') {
                    header.pop_back();
                }
                if (header != kWaterCsvHeader) {
                    failure_ = "CSV file has an invalid header: " +
                               filePath.string();
                }
            }
            if (failure_.empty()) {
                existing.seekg(-1, std::ios::end);
                char lastCharacter = '\0';
                existing.get(lastCharacter);
                if (!existing) {
                    failure_ = "cannot inspect CSV file tail: " +
                               filePath.string();
                } else {
                    separateIncompleteRecord = lastCharacter != '\n';
                }
            }
            existing.clear();
            existing.close();
            if (existing.fail() && failure_.empty()) {
                failure_ = "cannot close CSV validation file: " +
                           filePath.string();
            }
            if (!failure_.empty()) {
                return {false, failure_};
            }
        }

        std::string block;
        if (writeHeader) {
            block += kWaterCsvHeader;
            block += '\n';
        } else if (separateIncompleteRecord) {
            block += '\n';
        }
        for (std::size_t row = first; row < last; ++row) {
            block += pendingRows_[row].csv;
        }
        if (block.size() > kMaxDailyCsvBytes - existingSize) {
            failure_ = "CSV file would exceed the size limit: " +
                       filePath.string();
            return {false, failure_};
        }

        std::ofstream output(filePath,
                             std::ios::binary | std::ios::out | std::ios::app);
        if (!output) {
            failure_ = "cannot open CSV file for append: " + filePath.string();
            return {false, failure_};
        }
        output.write(block.data(), static_cast<std::streamsize>(block.size()));
        if (!output) {
            failure_ = "failed while writing CSV file: " + filePath.string();
        }
        if (failure_.empty()) {
            output.flush();
            if (!output) {
                failure_ = "failed while flushing CSV file: " +
                           filePath.string();
            }
        }
        output.close();
        if (!output) {
            if (failure_.empty()) {
                failure_ = "failed while closing CSV file: " + filePath.string();
            } else {
                failure_ += "; CSV file close also failed";
            }
        }
        if (!failure_.empty()) {
            return {false, failure_};
        }
        first = last;
    }
    pendingRows_.clear();
    return {};
}
