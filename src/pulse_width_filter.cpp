#include "pulse_width_filter.h"

bool PulseWidthFilter::onEdge(bool signalHigh, std::uint64_t timeMicros,
                              std::uint32_t minimumPulseWidthMicros) {
    if (signalHigh) {
        if (signalHigh_) {
            return false;
        }
        signalHigh_ = true;
        risingAtMicros_ = timeMicros;
        return minimumPulseWidthMicros == 0;
    }

    if (!signalHigh_) {
        return false;
    }
    signalHigh_ = false;
    return minimumPulseWidthMicros != 0 &&
           timeMicros - risingAtMicros_ >= minimumPulseWidthMicros;
}
