#pragma once

#include "config.h"

#include <cstdint>
#include <optional>

enum class LeakEvent {
    None,
    Started,
    Ended,
};

class LeakDetector {
public:
    explicit LeakDetector(const MonitorSettings& settings);

    LeakEvent update(double flowLitersPerMinute,
                     std::uint64_t intervalStartSeconds,
                     std::uint64_t intervalEndSeconds);

private:
    double thresholdLitersPerMinute_;
    std::uint64_t requiredDurationSeconds_;
    std::uint64_t maximumGapSeconds_;
    std::optional<std::uint64_t> candidateStartSeconds_;
    std::optional<std::uint64_t> gapStartSeconds_;
    bool alertActive_ = false;
};
