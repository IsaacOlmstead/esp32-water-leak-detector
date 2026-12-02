#include "state_store.h"

#include "file_safety.h"

#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>

namespace {
constexpr const char* kStateHeaderV1 = "WATER_MONITOR_STATE,1";
constexpr const char* kStateHeaderV2 = "WATER_MONITOR_STATE,2";
constexpr std::size_t kMaxStateFileBytes = 4096;

bool validLocalDate(const std::string& value) {
    if (value.empty()) {
        return true;
    }
    if (value.size() != 10) {
        return false;
    }
    try {
        (void)parseIso8601Utc(value + "T00:00:00Z");
        return true;
    } catch (const std::invalid_argument&) {
        return false;
    }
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

    const std::string contents =
        file_safety::readBounded(file, kMaxStateFileBytes, "state file");
    std::istringstream input(contents);
    std::string header;
    std::string localDate;
    double total = -1.0;
    double daily = -1.0;
    std::uint64_t bootCount = 0;
    if (!std::getline(input, header)) {
        throw std::runtime_error("state file is invalid: " + file.string());
    }
    if (!header.empty() && header.back() == '\r') {
        header.pop_back();
    }
    if ((header != kStateHeaderV1 && header != kStateHeaderV2) ||
        !(input >> total >> daily >> std::quoted(localDate)) ||
        !std::isfinite(total) || !std::isfinite(daily) || total < 0.0 ||
        daily < 0.0 || !validLocalDate(localDate) ||
        (header == kStateHeaderV2 && !(input >> bootCount))) {
        throw std::runtime_error("state file is invalid: " + file.string());
    }
    input >> std::ws;
    if (!input.eof()) {
        throw std::runtime_error("state file has unexpected trailing data: " +
                                 file.string());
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
    if (!validLocalDate(state.localDate)) {
        throw std::invalid_argument("cannot save invalid state date");
    }

    std::ostringstream output;
    output.imbue(std::locale::classic());
    output << kStateHeaderV2 << '\n' << std::setprecision(17)
           << state.totalVolumeLiters << ' ' << state.dailyVolumeLiters << ' '
           << std::quoted(state.localDate) << ' ' << state.bootCount << '\n';
    file_safety::writeAtomically(file, output.str(), "state file");
}
