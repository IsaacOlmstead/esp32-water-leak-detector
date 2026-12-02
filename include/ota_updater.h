#pragma once

#include <cstdint>

enum class OtaPublicStatus : std::uint8_t {
    Starting,
    Ready,
    WaitingForWifi,
    Checking,
    UpToDate,
    Downloading,
    Installing,
    Restarting,
    Validating,
    Confirmed,
    RolledBack,
    Failed,
};

enum class OtaPublicError : std::uint8_t {
    None,
    Configuration,
    Network,
    Time,
    ReleaseRejected,
    ImageRejected,
    Transfer,
    FlashWrite,
    Finalize,
    Restart,
    BootValidation,
    ServiceStart,
};

struct OtaStatusSnapshot {
    OtaPublicStatus status;
    OtaPublicError error;
};

bool startOtaUpdater();
OtaStatusSnapshot otaStatusSnapshot();
const char* otaStatusText(OtaPublicStatus status);
const char* otaErrorText(OtaPublicError error);
void setOtaStatus(OtaPublicStatus status,
                  OtaPublicError error = OtaPublicError::None);
