#pragma once

#include <cstdint>

class PulseWidthFilter {
public:
    bool onEdge(bool signalHigh, std::uint64_t timeMicros,
                std::uint32_t minimumPulseWidthMicros);

private:
    bool signalHigh_ = false;
    std::uint64_t risingAtMicros_ = 0;
};
