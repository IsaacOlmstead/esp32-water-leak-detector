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
                                    bool connected,
                                    bool attemptFailed = false);
    void failAttempt(std::uint32_t nowMillis);
    bool attemptTimedOut(std::uint32_t nowMillis) const;
    bool initialProfilesExhausted() const;
    WifiPublicStatus status(bool connected) const;

    static constexpr std::uint8_t kAttemptsPerNetwork = 2;
    static constexpr std::uint32_t kAttemptTimeoutMillis = 12000;
    static constexpr std::uint32_t kRoundPauseMillis = 60000;

private:
    static WifiNetwork otherNetwork(WifiNetwork network);

    WifiNetwork target_ = WifiNetwork::Primary;
    std::optional<WifiNetwork> active_;
    std::uint8_t attemptsOnTarget_ = 0;
    bool attemptInFlight_ = false;
    bool wasConnected_ = false;
    bool paused_ = false;
    std::uint32_t attemptStartedAt_ = 0;
    std::uint32_t pauseUntil_ = 0;
    bool initialProfilesExhausted_ = false;
};

const char* wifiPublicStatusText(WifiPublicStatus status);
