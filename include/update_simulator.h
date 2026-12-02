#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

enum class UpdateState {
    Idle,
    Checking,
    Downloading,
    Verifying,
    InstalledPendingConfirm,
    Confirmed,
    RolledBack,
};

enum class SimulatedUpdateFailure {
    None,
    FlashWrite,
    Finalize,
};

inline constexpr std::uint64_t kEsp32C3OtaSlotBytes = 0x1F0000;

struct ReleaseManifest {
    std::string version;
    std::string boardName;
    std::string firmwareFilename;
    std::uint64_t size = 0;
    std::string sha256;
    std::string signature;
};

class SignatureVerifier {
public:
    virtual ~SignatureVerifier() = default;
    virtual bool verify(const std::string& signedPayload,
                        const std::string& signature) const = 0;
};

ReleaseManifest parseReleaseManifest(const std::string& text);
std::string manifestSignedPayload(const ReleaseManifest& manifest);
std::string sha256Hex(const std::vector<std::uint8_t>& bytes);
const char* updateStateName(UpdateState state);

class UpdateSimulator {
public:
    UpdateSimulator(std::string boardName, std::string currentVersion,
                    const SignatureVerifier& verifier,
                    std::uint64_t checkIntervalSeconds = 3600,
                    std::uint64_t confirmationSeconds = 10,
                    std::size_t downloadChunkBytes = 256,
                    std::uint64_t maximumFirmwareBytes =
                        kEsp32C3OtaSlotBytes);

    void configureRelease(std::string manifestText,
                          std::vector<std::uint8_t> firmware,
                          std::optional<std::size_t> interruptAfterBytes =
                              std::nullopt,
                          SimulatedUpdateFailure failure =
                              SimulatedUpdateFailure::None);
    void tick(std::uint64_t simulatedSeconds, bool wifiAvailable,
              bool storageStarted, bool sensorStarted,
              bool mainLoopRunning = true);

    UpdateState state() const;
    const std::string& lastError() const;

private:
    void reject(std::uint64_t simulatedSeconds, std::string error);

    std::string boardName_;
    std::string currentVersion_;
    const SignatureVerifier& verifier_;
    std::uint64_t checkIntervalSeconds_;
    std::uint64_t confirmationSeconds_;
    std::size_t downloadChunkBytes_;
    std::uint64_t maximumFirmwareBytes_;
    std::optional<std::uint64_t> nextCheckSeconds_;
    std::optional<std::uint64_t> lastPendingTickSeconds_;
    std::uint64_t healthyLoopSeconds_ = 0;
    std::string manifestText_;
    std::vector<std::uint8_t> releaseFirmware_;
    std::optional<std::size_t> interruptAfterBytes_;
    SimulatedUpdateFailure injectedFailure_ = SimulatedUpdateFailure::None;
    std::optional<ReleaseManifest> manifest_;
    std::vector<std::uint8_t> downloadedFirmware_;
    UpdateState state_ = UpdateState::Idle;
    std::string lastError_;
};
