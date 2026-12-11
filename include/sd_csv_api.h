#pragma once

#include "csv_format.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

struct SdCsvSample {
    std::string timestamp;
    double flowRateLitersPerMinute = 0.0;
    double dailyChangeLiters = 0.0;
    std::uint64_t pulseCount = 0;
};

class SdCsvRepository {
public:
    virtual ~SdCsvRepository() = default;
    virtual bool forEachRecord(
        const std::string& date,
        const std::function<void(const SdCsvSample&)>& callback,
        std::string& error) = 0;
    virtual bool readDailyCsv(const std::string& date,
                              std::string& contents,
                              std::string& error) = 0;
    virtual bool importDailyCsv(const std::string& date,
                                const std::string& contents,
                                std::string& error) = 0;
    virtual bool writeExportFile(const std::string& contents,
                                 std::string& error) = 0;
};

bool parseSdCsvRecord(const std::string& line, SdCsvSample& sample);

class SdCsvApi {
public:
    explicit SdCsvApi(SdCsvRepository& repository);

    std::string historyJson(const std::string& range,
                            const std::string& lastUpdated);
    std::string dayJson(const std::string& date);
    std::string exportCsv(const std::string& date);
    void importCsv(const std::string& date, const std::string& contents);

    static constexpr std::size_t kMaxImportBytes = 32U * 1024U;
    static constexpr std::size_t kMaxExportBytes = 32U * 1024U;

private:
    SdCsvRepository& repository_;
};

bool validStorageApiToken(const std::string& expected,
                          const std::string& supplied);
