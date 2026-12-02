#pragma once

enum class FlowSensorStatus {
    Unavailable,
    NotDetected,
    Detected,
};

constexpr FlowSensorStatus flowSensorStatus(bool inputReady,
                                            bool pulseObserved) {
    if (!inputReady) {
        return FlowSensorStatus::Unavailable;
    }
    return pulseObserved ? FlowSensorStatus::Detected
                         : FlowSensorStatus::NotDetected;
}
