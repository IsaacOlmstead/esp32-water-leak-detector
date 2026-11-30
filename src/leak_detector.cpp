#include "leak_detector.h"

#include <cmath>
#include <limits>
#include <stdexcept>

LeakDetector::LeakDetector(const MonitorSettings& settings)
    : thresholdLitersPerMinute_(settings.leakMinFlowLitersPerMinute),
      requiredDurationSeconds_(0),
      maximumGapSeconds_(0) {
    settings.validate();
    const long double requiredSeconds =
        std::ceil(static_cast<long double>(settings.leakContinuousHours) * 3600);
    const long double maximumGapSeconds =
        std::ceil(static_cast<long double>(settings.leakMaxGapMinutes) * 60);
    const long double maximum =
        static_cast<long double>(std::numeric_limits<std::uint64_t>::max());
    if (requiredSeconds > maximum || maximumGapSeconds > maximum) {
        throw std::invalid_argument("leak timing setting is too large");
    }
    requiredDurationSeconds_ = static_cast<std::uint64_t>(requiredSeconds);
    maximumGapSeconds_ = static_cast<std::uint64_t>(maximumGapSeconds);
}

LeakEvent LeakDetector::update(double flowLitersPerMinute,
                              std::uint64_t intervalStartSeconds,
                              std::uint64_t intervalEndSeconds) {
    if (!std::isfinite(flowLitersPerMinute) || flowLitersPerMinute < 0.0 ||
        intervalEndSeconds < intervalStartSeconds) {
        throw std::invalid_argument("invalid leak detector sample");
    }

    if (flowLitersPerMinute > thresholdLitersPerMinute_) {
        if (gapStartSeconds_.has_value()) {
            const std::uint64_t gapSeconds =
                intervalStartSeconds > *gapStartSeconds_
                    ? intervalStartSeconds - *gapStartSeconds_
                    : 0;
            if (gapSeconds > maximumGapSeconds_) {
                const bool ended = alertActive_;
                candidateStartSeconds_ = intervalStartSeconds;
                alertActive_ = false;
                gapStartSeconds_.reset();
                if (ended) {
                    return LeakEvent::Ended;
                }
            } else {
                gapStartSeconds_.reset();
            }
        } else if (!candidateStartSeconds_.has_value()) {
            candidateStartSeconds_ = intervalStartSeconds;
        }

        if (!alertActive_ && candidateStartSeconds_.has_value() &&
            intervalEndSeconds - *candidateStartSeconds_ >=
                requiredDurationSeconds_) {
            alertActive_ = true;
            return LeakEvent::Started;
        }
        return LeakEvent::None;
    }

    if (!candidateStartSeconds_.has_value()) {
        return LeakEvent::None;
    }
    if (!gapStartSeconds_.has_value()) {
        gapStartSeconds_ = intervalStartSeconds;
    }
    const std::uint64_t gapSeconds =
        intervalEndSeconds > *gapStartSeconds_
            ? intervalEndSeconds - *gapStartSeconds_
            : 0;
    if (gapSeconds > maximumGapSeconds_) {
        const bool ended = alertActive_;
        candidateStartSeconds_.reset();
        gapStartSeconds_.reset();
        alertActive_ = false;
        return ended ? LeakEvent::Ended : LeakEvent::None;
    }
    return LeakEvent::None;
}
