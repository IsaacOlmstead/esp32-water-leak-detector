#pragma once

#include <cstdint>
#include <optional>

enum class WifiNetwork {
    Primary,
    Backup,
};

enum class WifiPublicStatus {
    WaitingForPrimary,
    ConnectingToPrimary,
    ConnectedToPrimary,
    WaitingForBackup,
    ConnectingToBackup,
    ConnectedToBackup,
};

class WifiFailover {
public:
    std::optional<WifiNetwork> poll(std::uint32_t nowMillis,
                                    bool connected);
    void failAttempt(std::uint32_t nowMillis);
    bool initialProfilesExhausted() const;
    WifiPublicStatus status(bool connected) const;

    static constexpr std::uint8_t kAttemptsPerNetwork = 3;
    static constexpr std::uint32_t kAttemptTimeoutMillis = 15000;

private:
    static WifiNetwork otherNetwork(WifiNetwork network);

    WifiNetwork target_ = WifiNetwork::Primary;
    std::optional<WifiNetwork> active_;
    std::uint8_t attemptsOnTarget_ = 0;
    std::uint8_t backoffIndex_ = 0;
    bool attemptInFlight_ = false;
    bool wasConnected_ = false;
    std::uint32_t attemptStartedAt_ = 0;
    std::uint32_t nextAttemptAt_ = 0;
    bool initialProfilesExhausted_ = false;
};

const char* wifiPublicStatusText(WifiPublicStatus status);
