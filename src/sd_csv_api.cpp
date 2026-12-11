#include "sd_csv_api.h"

#include "flow_monitor.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {
struct Bucket {
    double flowTotal = 0.0;
    std::size_t sampleCount = 0;
    std::uint64_t pulseCount = 0;
};

bool validDate(const std::string& date) {
    if (date.size() != 10) {
        return false;
    }
    try {
        (void)parseIso8601Utc(date + "T00:00:00Z");
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::optional<std::int64_t> parseCsvTimestamp(const std::string& value) {
    if (value.size() < 20) {
        return std::nullopt;
    }
    try {
        const auto local = parseIso8601Utc(value.substr(0, 19) + "Z");
        if (!local) {
            return std::nullopt;
        }
        if (value.size() == 20 && value[19] == 'Z') {
            return local;
        }
        if (value.size() != 25 || (value[19] != '+' && value[19] != '-') ||
            value[22] != ':') {
            return std::nullopt;
        }
        const int hours = std::stoi(value.substr(20, 2));
        const int minutes = std::stoi(value.substr(23, 2));
        if (hours > 14 || minutes > 59 || (hours == 14 && minutes != 0)) {
            return std::nullopt;
        }
        const int offsetMinutes = (hours * 60 + minutes) *
                                  (value[19] == '+' ? 1 : -1);
        return *local - static_cast<std::int64_t>(offsetMinutes) * 60;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string dateFromTimestamp(const std::string& timestamp) {
    if (timestamp.size() < 10) {
        return {};
    }
    const std::string date = timestamp.substr(0, 10);
    return validDate(date) ? date : std::string{};
}

std::string dateForDay(std::int64_t dayNumber) {
    return formatIso8601Local(dayNumber * 86400, 0).substr(0, 10);
}

std::string jsonString(const std::string& value) {
    std::ostringstream result;
    result << '"';
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': result << "\\\""; break;
            case '\\': result << "\\\\"; break;
            case '\b': result << "\\b"; break;
            case '\f': result << "\\f"; break;
            case '\n': result << "\\n"; break;
            case '\r': result << "\\r"; break;
            case '\t': result << "\\t"; break;
            default:
                if (ch < 0x20) {
                    result << "\\u" << std::hex << std::setw(4)
                           << std::setfill('0') << static_cast<int>(ch)
                           << std::dec;
                } else {
                    result << static_cast<char>(ch);
                }
        }
    }
    result << '"';
    return result.str();
}

bool parseNumber(const std::string& value, double& output) {
    try {
        std::size_t consumed = 0;
        output = std::stod(value, &consumed);
        return consumed == value.size() && std::isfinite(output);
    } catch (const std::exception&) {
        return false;
    }
}

bool parseUnsigned(const std::string& value, std::uint64_t& output) {
    if (value.empty()) {
        return false;
    }
    const auto parsed =
        std::from_chars(value.data(), value.data() + value.size(), output);
    return parsed.ec == std::errc{} &&
           parsed.ptr == value.data() + value.size();
}

std::vector<std::string> splitCsv(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t position = 0;
    while (true) {
        std::string field;
        if (position < line.size() && line[position] == '"') {
            ++position;
            bool closed = false;
            while (position < line.size()) {
                if (line[position] != '"') {
                    field += line[position++];
                } else if (position + 1 < line.size() &&
                           line[position + 1] == '"') {
                    field += '"';
                    position += 2;
                } else {
                    ++position;
                    closed = true;
                    break;
                }
            }
            if (!closed ||
                (position < line.size() && line[position] != ',')) {
                return {};
            }
        } else {
            while (position < line.size() && line[position] != ',') {
                if (line[position] == '"') {
                    return {};
                }
                field += line[position++];
            }
        }
        fields.push_back(std::move(field));
        if (position == line.size()) {
            break;
        }
        ++position;
        if (position == line.size()) {
            fields.emplace_back();
            break;
        }
    }
    return fields;
}

bool parseCsvRecord(const std::string& line, SdCsvSample& sample) {
    if (line.size() > kMaxCsvRecordBytes) {
        return false;
    }
    const auto fields = splitCsv(line);
    if (fields.size() != 12 || !parseCsvTimestamp(fields[0])) {
        return false;
    }
    double flow = 0.0;
    double total = 0.0;
    double daily = 0.0;
    double change = 0.0;
    std::uint64_t pulseCount = 0;
    std::uint64_t uptime = 0;
    std::uint64_t bootCount = 0;
    if (!parseNumber(fields[1], flow) || flow < 0.0 ||
        !parseNumber(fields[2], total) || total < 0.0 ||
        !parseNumber(fields[3], daily) || daily < 0.0 ||
        !parseNumber(fields[4], change) || change < 0.0 ||
        !parseUnsigned(fields[5], pulseCount) ||
        !parseUnsigned(fields[6], uptime) ||
        (fields[7] != "true" && fields[7] != "false") ||
        !parseUnsigned(fields[10], bootCount) ||
        (!fields[11].empty() && fields[11] != "start" &&
         fields[11] != "end")) {
        return false;
    }
    sample = {fields[0], flow, change, pulseCount};
    return true;
}

void validateImport(const std::string& date, const std::string& contents) {
    if (!validDate(date)) {
        throw std::invalid_argument("date must be a valid YYYY-MM-DD date");
    }
    if (contents.empty() || contents.size() > SdCsvApi::kMaxImportBytes) {
        throw std::invalid_argument("CSV import is empty or exceeds 32 KiB");
    }
    if (contents.back() != '\n') {
        throw std::invalid_argument("CSV import ends with an incomplete record");
    }

    std::size_t start = 0;
    const std::size_t headerEnd = contents.find('\n');
    if (headerEnd == std::string::npos ||
        contents.substr(0, headerEnd) != kWaterCsvHeader) {
        throw std::invalid_argument("CSV import has an invalid header");
    }
    start = headerEnd + 1;
    std::size_t recordCount = 0;
    while (start < contents.size()) {
        const std::size_t end = contents.find('\n', start);
        if (end == std::string::npos || end - start > kMaxCsvRecordBytes) {
            throw std::invalid_argument("CSV import contains an invalid record");
        }
        const std::string line = contents.substr(start, end - start);
        if (line.empty()) {
            throw std::invalid_argument("CSV import contains an empty record");
        }
        SdCsvSample sample;
        if (!parseCsvRecord(line, sample) ||
            dateFromTimestamp(sample.timestamp) != date) {
            throw std::invalid_argument(
                "CSV import contains a malformed or mismatched record");
        }
        ++recordCount;
        if (recordCount > 10000) {
            throw std::invalid_argument("CSV import contains too many records");
        }
        start = end + 1;
    }
    if (recordCount == 0) {
        throw std::invalid_argument("CSV import contains no records");
    }
}

std::string historyResponse(const std::string& range,
                            const std::vector<Bucket>& buckets,
                            const std::array<double, 14>& dailyTotals,
                            std::int64_t now,
                            std::int64_t currentDay) {
    const std::size_t bucketSeconds =
        range == "1m" ? 10 : range == "1h" ? 60 : range == "24h" ? 300
                                                                  : 3600;
    const std::size_t bucketCount =
        range == "1m" ? 6 : range == "1h" ? 60 : range == "24h" ? 288
                                                                 : 14 * 24;
    const std::int64_t rangeSeconds =
        static_cast<std::int64_t>(bucketCount * bucketSeconds);
    const std::int64_t start = now - rangeSeconds;
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(8) << "{\"range\":" << jsonString(range)
           << ",\"points\":[";
    for (std::size_t i = 0; i < buckets.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        const std::int64_t pointTime =
            start + static_cast<std::int64_t>((i + 1) * bucketSeconds);
        const double flow =
            buckets[i].sampleCount == 0
                ? 0.0
                : buckets[i].flowTotal /
                      static_cast<double>(buckets[i].sampleCount);
        output << "{\"timestamp\":"
               << jsonString(formatIso8601Local(pointTime, 0))
               << ",\"flow_lpm\":" << flow << ",\"pulse_count\":"
               << buckets[i].pulseCount << '}';
    }
    output << "],\"daily_totals\":[";
    for (std::size_t i = 0; i < dailyTotals.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        output << "{\"date\":"
               << jsonString(dateForDay(currentDay -
                                        static_cast<std::int64_t>(13 - i)))
               << ",\"volume_l\":" << dailyTotals[i] << '}';
    }
    output << "]}";
    return output.str();
}
}  // namespace

SdCsvApi::SdCsvApi(SdCsvRepository& repository) : repository_(repository) {}

bool parseSdCsvRecord(const std::string& line, SdCsvSample& sample) {
    return parseCsvRecord(line, sample);
}

std::string SdCsvApi::historyJson(const std::string& range,
                                  const std::string& lastUpdated) {
    if (range != "1m" && range != "1h" && range != "24h" &&
        range != "14d") {
        throw std::invalid_argument("range must be 1m, 1h, 24h, or 14d");
    }
    const auto now = parseCsvTimestamp(lastUpdated);
    if (!now) {
        return "{\"range\":" + jsonString(range) +
               ",\"points\":[],\"daily_totals\":[]}";
    }
    const std::size_t bucketSeconds =
        range == "1m" ? 10 : range == "1h" ? 60 : range == "24h" ? 300
                                                                  : 3600;
    const std::size_t bucketCount =
        range == "1m" ? 6 : range == "1h" ? 60 : range == "24h" ? 288
                                                                 : 14 * 24;
    const std::string currentDate = dateFromTimestamp(lastUpdated);
    const auto currentDateUtc =
        parseIso8601Utc(currentDate + "T00:00:00Z");
    if (!currentDateUtc) {
        return "{\"range\":" + jsonString(range) +
               ",\"points\":[],\"daily_totals\":[]}";
    }
    const std::int64_t currentDay = *currentDateUtc / 86400;
    const std::int64_t firstDay = currentDay - 13;
    std::vector<Bucket> buckets(bucketCount);
    std::array<double, 14> dailyTotals{};

    for (std::int64_t day = firstDay; day <= currentDay; ++day) {
        const std::string date = dateForDay(day);
        std::string error;
        if (!repository_.forEachRecord(
                date,
                [&](const SdCsvSample& sample) {
                    const auto timestamp =
                        parseCsvTimestamp(sample.timestamp);
                    if (!timestamp || *timestamp > *now) {
                        return;
                    }
                    const std::string sampleDate =
                        dateFromTimestamp(sample.timestamp);
                    const auto sampleDateUtc =
                        parseIso8601Utc(sampleDate + "T00:00:00Z");
                    if (!sampleDateUtc) {
                        return;
                    }
                    const std::int64_t sampleDay =
                        *sampleDateUtc / 86400;
                    const std::int64_t dailyOffset =
                        currentDay - sampleDay;
                    if (dailyOffset >= 0 && dailyOffset < 14) {
                        dailyTotals[static_cast<std::size_t>(
                            13 - dailyOffset)] += sample.dailyChangeLiters;
                    }
                    const std::int64_t fromStart =
                        *timestamp - (*now -
                                      static_cast<std::int64_t>(
                                          bucketCount * bucketSeconds));
                    if (fromStart < 0) {
                        return;
                    }
                    const std::size_t bucket = std::min(
                        static_cast<std::size_t>(fromStart / bucketSeconds),
                        buckets.size() - 1);
                    buckets[bucket].flowTotal +=
                        sample.flowRateLitersPerMinute;
                    ++buckets[bucket].sampleCount;
                    const auto remainingPulses =
                        std::numeric_limits<std::uint64_t>::max() -
                        buckets[bucket].pulseCount;
                    buckets[bucket].pulseCount +=
                        std::min(sample.pulseCount, remainingPulses);
                },
                error)) {
            throw std::runtime_error(error.empty()
                                         ? "could not read SD history"
                                         : error);
        }
    }
    return historyResponse(range, buckets, dailyTotals, *now, currentDay);
}

std::string SdCsvApi::dayJson(const std::string& date) {
    if (!validDate(date)) {
        throw std::invalid_argument("date must be a valid YYYY-MM-DD date");
    }
    constexpr std::size_t kMaxReturnedSamples = 500;
    std::ostringstream samples;
    samples.imbue(std::locale::classic());
    samples << std::setprecision(8);
    std::size_t returned = 0;
    std::size_t totalRecords = 0;
    double totalLiters = 0.0;
    std::string error;
    if (!repository_.forEachRecord(
            date,
            [&](const SdCsvSample& sample) {
                ++totalRecords;
                totalLiters += sample.dailyChangeLiters;
                if (returned < kMaxReturnedSamples) {
                    if (returned != 0) {
                        samples << ',';
                    }
                    samples << "{\"timestamp\":" << jsonString(sample.timestamp)
                            << ",\"flow_lpm\":"
                            << sample.flowRateLitersPerMinute
                            << ",\"volume_l\":"
                            << sample.dailyChangeLiters << '}';
                    ++returned;
                }
            },
            error)) {
        throw std::runtime_error(error.empty()
                                     ? "could not read SD daily log"
                                     : error);
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(8) << "{\"date\":" << jsonString(date)
           << ",\"samples\":[" << samples.str() << "],\"total_liters\":"
           << totalLiters << ",\"truncated\":"
           << (totalRecords > returned ? "true" : "false") << '}';
    return output.str();
}

std::string SdCsvApi::exportCsv(const std::string& date) {
    if (!validDate(date)) {
        throw std::invalid_argument("date must be a valid YYYY-MM-DD date");
    }
    std::string contents;
    std::string error;
    if (!repository_.readDailyCsv(date, contents, error)) {
        throw std::runtime_error(error.empty()
                                     ? "could not export SD daily log"
                                     : error);
    }
    validateImport(date, contents);
    if (contents.size() > kMaxExportBytes) {
        throw std::runtime_error("daily CSV exceeds the 32 KiB export limit");
    }
    if (!repository_.writeExportFile(contents, error)) {
        throw std::runtime_error(error.empty()
                                     ? "could not finalize SD export"
                                     : error);
    }
    return contents;
}

void SdCsvApi::importCsv(const std::string& date,
                         const std::string& contents) {
    validateImport(date, contents);
    std::string error;
    if (!repository_.importDailyCsv(date, contents, error)) {
        throw std::runtime_error(error.empty()
                                     ? "could not import SD daily log"
                                     : error);
    }
}

bool validStorageApiToken(const std::string& expected,
                          const std::string& supplied) {
    if (expected.empty() || expected.size() != supplied.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        difference |= static_cast<unsigned char>(expected[i] ^ supplied[i]);
    }
    return difference == 0;
}
