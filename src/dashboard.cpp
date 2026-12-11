#include "dashboard.h"

#include "csv_format.h"
#include "flow_monitor.h"

#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <locale>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
struct CsvSample {
    std::string timestamp;
    double flowRate = 0.0;
    double dailyChange = 0.0;
    std::uint64_t pulseCount = 0;
};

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

bool parseNumber(const std::string& value, double& output) {
    try {
        std::size_t consumed = 0;
        output = std::stod(value, &consumed);
        return consumed == value.size() && std::isfinite(output);
    } catch (const std::exception&) {
        return false;
    }
}

std::optional<std::int64_t> parseCsvTimestamp(const std::string& value) {
    if (value.size() < 20) {
        return std::nullopt;
    }
    const std::string local = value.substr(0, 19);
    try {
        const auto localEpoch = parseIso8601Utc(local + "Z");
        if (!localEpoch) {
            return std::nullopt;
        }
        if (value.size() == 20 && value[19] == 'Z') {
            return localEpoch;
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
        const int offset = (hours * 60 + minutes) *
                           (value[19] == '+' ? 1 : -1);
        return *localEpoch - static_cast<std::int64_t>(offset) * 60;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool parseUnsigned(const std::string& value, std::uint64_t& output) {
    if (value.empty()) {
        return false;
    }
    const auto result =
        std::from_chars(value.data(), value.data() + value.size(), output);
    return result.ec == std::errc{} &&
           result.ptr == value.data() + value.size();
}

bool parseCsvRecord(const std::vector<std::string>& fields,
                    CsvSample& sample) {
    if (fields.size() != 12 || !parseCsvTimestamp(fields[0])) {
        return false;
    }
    double flow = 0.0;
    double total = 0.0;
    double daily = 0.0;
    double dailyChange = 0.0;
    std::uint64_t pulseCount = 0;
    std::uint64_t uptime = 0;
    std::uint64_t bootCount = 0;
    if (!parseNumber(fields[1], flow) || flow < 0.0 ||
        !parseNumber(fields[2], total) || total < 0.0 ||
        !parseNumber(fields[3], daily) || daily < 0.0 ||
        !parseNumber(fields[4], dailyChange) || dailyChange < 0.0 ||
        !parseUnsigned(fields[5], pulseCount) ||
        !parseUnsigned(fields[6], uptime) ||
        (fields[7] != "true" && fields[7] != "false") ||
        !parseUnsigned(fields[10], bootCount) ||
        (!fields[11].empty() && fields[11] != "start" &&
         fields[11] != "end")) {
        return false;
    }
    sample = {fields[0], flow, dailyChange, pulseCount};
    return true;
}

std::string formatUtc(std::int64_t value) {
    return formatIso8601Local(value, 0);
}

std::string dateFromTimestamp(const std::string& value) {
    if (value.size() < 10) {
        return {};
    }
    const std::string date = value.substr(0, 10);
    try {
        (void)parseIso8601Utc(date + "T00:00:00Z");
        return date;
    } catch (const std::exception&) {
        return {};
    }
}

std::string dateForDay(std::int64_t dayNumber) {
    return formatUtc(dayNumber * 86400).substr(0, 10);
}

template <typename Callback>
void streamDay(const std::filesystem::path& csvPath, Callback callback) {
    std::error_code fileError;
    const bool exists = std::filesystem::exists(csvPath, fileError);
    if (fileError) {
        throw std::runtime_error("cannot inspect daily CSV: " +
                                 fileError.message());
    }
    if (!exists) {
        return;
    }
    const std::uintmax_t fileSize =
        std::filesystem::file_size(csvPath, fileError);
    if (fileError) {
        throw std::runtime_error("cannot inspect daily CSV size: " +
                                 fileError.message());
    }
    if (fileSize > kMaxDailyCsvBytes) {
        throw std::runtime_error("daily CSV exceeds the size limit: " +
                                 csvPath.string());
    }
    std::ifstream input(csvPath, std::ios::binary);
    if (!input) {
        throw std::runtime_error("cannot open daily CSV: " +
                                 csvPath.string());
    }
    std::string failure;
    std::string line;
    if (!std::getline(input, line) || input.eof()) {
        failure = "daily CSV is missing a complete header: " +
                  csvPath.string();
    } else {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line != kWaterCsvHeader) {
            failure = "daily CSV has an unsupported format: " +
                      csvPath.string();
        }
    }
    while (failure.empty() && std::getline(input, line)) {
        if (line.size() > kMaxCsvRecordBytes) {
            failure = "daily CSV record exceeds the size limit: " +
                      csvPath.string();
            break;
        }
        if (input.eof()) {
            break;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const auto fields = splitCsv(line);
        CsvSample sample;
        if (!parseCsvRecord(fields, sample)) {
            continue;
        }
        callback(sample);
    }
    if (input.bad() && failure.empty()) {
        failure = "cannot read daily CSV: " + csvPath.string();
    }
    input.clear();
    input.close();
    if (input.fail() && failure.empty()) {
        failure = "cannot close daily CSV: " + csvPath.string();
    }
    if (!failure.empty()) {
        throw std::runtime_error(failure);
    }
}

struct Bucket {
    double flowTotal = 0.0;
    std::size_t samples = 0;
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

std::string errorResponse(const std::string& error) {
    return "{\"error\":" + jsonString(error) + "}";
}
}  // namespace

DashboardApi::DashboardApi(std::filesystem::path csvDirectory,
                           DashboardStatus status)
    : csvDirectory_(std::move(csvDirectory)), status_(std::move(status)) {}

std::string DashboardApi::statusJson() const {
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(10)
           << "{\"flow_rate_lpm\":" << status_.flowRateLitersPerMinute
           << ",\"today_liters\":" << status_.todayLiters
           << ",\"lifetime_liters\":" << status_.lifetimeLiters
           << ",\"leak_alert\":" << (status_.leakAlert ? "true" : "false")
           << ",\"uptime_seconds\":" << status_.uptimeSeconds
           << ",\"boot_count\":" << status_.bootCount
           << ",\"firmware_version\":" << jsonString(status_.firmwareVersion)
           << ",\"sd_status\":" << jsonString(status_.sdStatus)
           << ",\"sd_message\":" << jsonString(status_.sdMessage)
           << ",\"sd_error\":" << jsonString(status_.sdError)
           << ",\"last_updated\":" << jsonString(status_.lastUpdated) << '}';
    return output.str();
}

std::string DashboardApi::historyJson(const std::string& range) const {
    if (range != "1m" && range != "1h" && range != "24h" &&
        range != "14d") {
        throw std::invalid_argument("range must be 1m, 1h, 24h, or 14d");
    }
    const std::size_t bucketSeconds =
        range == "1m" ? 10 : range == "1h" ? 60 : range == "24h" ? 300
                                                                  : 3600;
    const std::size_t bucketCount =
        range == "1m" ? 6 : range == "1h" ? 60 : range == "24h" ? 288
                                                                 : 14 * 24;
    const auto now = parseCsvTimestamp(status_.lastUpdated);
    if (!now) {
        return "{\"range\":" + jsonString(range) +
               ",\"points\":[],\"daily_totals\":[]}";
    }
    std::vector<Bucket> buckets(bucketCount);
    std::array<double, 14> dailyTotals{};

    if (status_.sdStatus == "available" && now) {
        const std::string anchorDate = dateFromTimestamp(status_.lastUpdated);
        const auto anchorDateUtc =
            parseIso8601Utc(anchorDate + "T00:00:00Z");
        const std::int64_t lastDay = *anchorDateUtc / 86400;
        const std::int64_t firstDay = lastDay - 13;
        for (std::int64_t day = firstDay; day <= lastDay; ++day) {
            const std::string date = dateForDay(day);
            streamDay(csvDirectory_ / ("water_" + date + ".csv"),
                      [&](const CsvSample& sample) {
                const auto timestamp = parseCsvTimestamp(sample.timestamp);
                if (!timestamp || *timestamp > *now) {
                    return;
                }
                const std::string sampleDate =
                    dateFromTimestamp(sample.timestamp);
                const auto sampleDateUtc =
                    parseIso8601Utc(sampleDate + "T00:00:00Z");
                const std::int64_t sampleDay = *sampleDateUtc / 86400;
                const std::int64_t offset = lastDay - sampleDay;
                if (offset >= 0 && offset < 14) {
                    dailyTotals[static_cast<std::size_t>(13 - offset)] +=
                        sample.dailyChange;
                }
                const std::int64_t fromStart =
                    *timestamp - (*now - static_cast<std::int64_t>(
                                              bucketCount * bucketSeconds));
                if (fromStart < 0) {
                    return;
                }
                const std::size_t bucket =
                    static_cast<std::size_t>(fromStart / bucketSeconds);
                const std::size_t boundedBucket =
                    std::min(bucket, buckets.size() - 1);
                buckets[boundedBucket].flowTotal += sample.flowRate;
                ++buckets[boundedBucket].samples;
                const auto remainingPulses =
                    std::numeric_limits<std::uint64_t>::max() -
                    buckets[boundedBucket].pulseCount;
                buckets[boundedBucket].pulseCount +=
                    std::min(sample.pulseCount, remainingPulses);
            });
        }
    }

    const std::int64_t rangeSeconds =
        static_cast<std::int64_t>(bucketCount * bucketSeconds);
    const std::int64_t end = *now;
    const std::int64_t start = end - rangeSeconds;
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
        const Bucket& bucket = buckets[i];
        const double flow = bucket.samples == 0
                                ? 0.0
                                : bucket.flowTotal /
                                      static_cast<double>(bucket.samples);
        output << "{\"timestamp\":" << jsonString(formatUtc(pointTime))
               << ",\"flow_lpm\":" << flow << ",\"pulse_count\":"
               << bucket.pulseCount << '}';
    }
    output << "],\"daily_totals\":[";
    const std::string anchorDate = dateFromTimestamp(status_.lastUpdated);
    const auto anchorDateUtc =
        anchorDate.empty() ? std::optional<std::int64_t>{}
                           : parseIso8601Utc(anchorDate + "T00:00:00Z");
    const auto lastDateEpoch = anchorDateUtc.value_or(0) / 86400;
    for (std::size_t i = 0; i < dailyTotals.size(); ++i) {
        if (i != 0) {
            output << ',';
        }
        const auto day = lastDateEpoch -
                         static_cast<std::int64_t>(13 - i);
        output << "{\"date\":" << jsonString(dateForDay(day))
               << ",\"volume_l\":" << dailyTotals[i] << '}';
    }
    output << "]}";
    return output.str();
}

std::string DashboardApi::dayJson(const std::string& date) const {
    if (!validDate(date)) {
        throw std::invalid_argument("date must be a valid YYYY-MM-DD date");
    }
    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << std::setprecision(8) << "{\"date\":" << jsonString(date)
           << ",\"samples\":[";
    bool first = true;
    double total = 0.0;
    if (status_.sdStatus == "available") {
        streamDay(csvDirectory_ / ("water_" + date + ".csv"),
                  [&](const CsvSample& sample) {
            if (!first) {
                output << ',';
            }
            first = false;
            total += sample.dailyChange;
            output << "{\"timestamp\":" << jsonString(sample.timestamp)
                   << ",\"flow_lpm\":" << sample.flowRate
                   << ",\"volume_l\":" << sample.dailyChange << '}';
        });
    }
    output << "],\"total_liters\":" << total << '}';
    return output.str();
}

DashboardResponse DashboardApi::handle(const DashboardRequest& request) const {
    if (request.method != "GET") {
        return {405, "application/json", errorResponse("method not allowed")};
    }
    if (request.path == "/") {
        return {200, "text/html; charset=utf-8", dashboardIndexHtml()};
    }
    if (request.path == "/chart.js") {
        return {200, "application/javascript; charset=utf-8", dashboardChartJs()};
    }
    try {
        if (request.path == "/api/status") {
            if (!request.query.empty()) {
                throw std::invalid_argument("status does not accept parameters");
            }
            return {200, "application/json", statusJson()};
        }
        if (request.path == "/api/history") {
            constexpr char prefix[] = "range=";
            if (request.query.rfind(prefix, 0) != 0 ||
                request.query.find('&') != std::string::npos) {
                throw std::invalid_argument(
                    "history requires range=1m, 1h, 24h, or 14d");
            }
            return {200, "application/json",
                    historyJson(request.query.substr(sizeof(prefix) - 1))};
        }
        if (request.path == "/api/day") {
            constexpr char prefix[] = "date=";
            if (request.query.rfind(prefix, 0) != 0 ||
                request.query.find('&') != std::string::npos) {
                throw std::invalid_argument("day requires date=YYYY-MM-DD");
            }
            return {200, "application/json",
                    dayJson(request.query.substr(sizeof(prefix) - 1))};
        }
        if (request.path.rfind("/api/", 0) == 0) {
            return {404, "application/json", errorResponse("not found")};
        }
        return {404, "text/plain; charset=utf-8", "Not found"};
    } catch (const std::invalid_argument& error) {
        return {400, "application/json", errorResponse(error.what())};
    } catch (const std::runtime_error&) {
        return {500, "application/json",
                errorResponse("dashboard storage unavailable")};
    }
}
