#include "state_store.h"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {
constexpr const char* kStateHeaderV1 = "WATER_MONITOR_STATE,1";
constexpr const char* kStateHeaderV2 = "WATER_MONITOR_STATE,2";

std::error_code replaceFile(const std::filesystem::path& source,
                            const std::filesystem::path& destination) {
#ifdef _WIN32
    if (!MoveFileExW(source.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return {static_cast<int>(GetLastError()), std::system_category()};
    }
    return {};
#else
    std::error_code error;
    std::filesystem::rename(source, destination, error);
    return error;
#endif
}
}  // namespace

PersistedState loadState(const std::filesystem::path& file) {
    std::error_code error;
    if (!std::filesystem::exists(file, error)) {
        if (error) {
            throw std::runtime_error("cannot inspect state file: " +
                                     error.message());
        }
        return {};
    }

    std::ifstream input(file);
    if (!input) {
        throw std::runtime_error("cannot open state file: " + file.string());
    }
    std::string header;
    std::string localDate;
    double total = -1.0;
    double daily = -1.0;
    std::uint64_t bootCount = 0;
    if (!std::getline(input, header) ||
        (header != kStateHeaderV1 && header != kStateHeaderV2) ||
        !(input >> total >> daily >> std::quoted(localDate)) ||
        !std::isfinite(total) || !std::isfinite(daily) || total < 0.0 ||
        daily < 0.0 ||
        (header == kStateHeaderV2 && !(input >> bootCount))) {
        throw std::runtime_error("state file is invalid: " + file.string());
    }
    return {total, daily, localDate, bootCount};
}

void saveStateAtomically(const std::filesystem::path& file,
                         const PersistedState& state) {
    if (!std::isfinite(state.totalVolumeLiters) ||
        !std::isfinite(state.dailyVolumeLiters) ||
        state.totalVolumeLiters < 0.0 || state.dailyVolumeLiters < 0.0) {
        throw std::invalid_argument("cannot save invalid volume state");
    }
    if (!file.parent_path().empty()) {
        std::error_code directoryError;
        std::filesystem::create_directories(file.parent_path(), directoryError);
        if (directoryError) {
            throw std::runtime_error("cannot create state directory: " +
                                     directoryError.message());
        }
    }

    std::filesystem::path temporary = file;
    temporary += ".tmp";
    {
        std::ofstream output(temporary, std::ios::out | std::ios::trunc);
        if (!output) {
            throw std::runtime_error("cannot open temporary state file: " +
                                     temporary.string());
        }
        output << kStateHeaderV2 << '\n' << std::setprecision(17)
               << state.totalVolumeLiters << ' ' << state.dailyVolumeLiters
               << ' ' << std::quoted(state.localDate) << ' ' << state.bootCount
               << '\n';
        output.flush();
        if (!output) {
            throw std::runtime_error("failed while writing state file: " +
                                     temporary.string());
        }
    }

    const std::error_code renameError = replaceFile(temporary, file);
    if (renameError) {
        std::error_code cleanupError;
        std::filesystem::remove(temporary, cleanupError);
        throw std::runtime_error("cannot replace state file: " +
                                 renameError.message());
    }
}
