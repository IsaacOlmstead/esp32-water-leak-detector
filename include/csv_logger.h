#pragma once

#include "flow_monitor.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

struct LogResult {
    bool success = true;
    std::string error;
};

class CsvLogger {
public:
    explicit CsvLogger(std::filesystem::path outputDirectory,
                       std::size_t flushEveryRows = 3);

    LogResult append(const Measurement& measurement);
    LogResult flush();

private:
    struct BufferedRow {
        std::filesystem::path file;
        std::string csv;
    };

    std::filesystem::path outputDirectory_;
    std::size_t flushEveryRows_;
    std::vector<BufferedRow> pendingRows_;
    std::string failure_;
};
