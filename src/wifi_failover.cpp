#include "wifi_failover.h"

std::optional<WifiNetwork> WifiFailover::poll(std::uint32_t nowMillis,
                                              bool connected,
                                              bool attemptFailed) {
    if (connected) {
        active_ = target_;
        attemptInFlight_ = false;
        attemptsOnTarget_ = 0;
        wasConnected_ = true;
        paused_ = false;
        initialProfilesExhausted_ = false;
        return std::nullopt;
    }

    if (wasConnected_) {
        wasConnected_ = false;
        if (active_) {
            target_ = *active_;
            active_.reset();
        }
        attemptsOnTarget_ = 0;
        paused_ = false;
        initialProfilesExhausted_ = false;
    }

    if (paused_) {
        if (static_cast<std::int32_t>(nowMillis - pauseUntil_) < 0) {
            return std::nullopt;
        }
        paused_ = false;
    }

    if (attemptInFlight_) {
        if (!attemptFailed && !attemptTimedOut(nowMillis)) {
            return std::nullopt;
        }
        failAttempt(nowMillis);
        if (paused_) {
            return std::nullopt;
        }
    }
    attemptInFlight_ = true;
    attemptStartedAt_ = nowMillis;
    ++attemptsOnTarget_;
    return target_;
}

void WifiFailover::failAttempt(std::uint32_t nowMillis) {
    if (!attemptInFlight_) {
        return;
    }
    attemptInFlight_ = false;
    if (attemptsOnTarget_ >= kAttemptsPerNetwork) {
        attemptsOnTarget_ = 0;
        target_ = otherNetwork(target_);
        if (target_ == WifiNetwork::Primary) {
            initialProfilesExhausted_ = true;
            paused_ = true;
            pauseUntil_ = nowMillis + kRoundPauseMillis;
        }
    }
}

bool WifiFailover::attemptTimedOut(std::uint32_t nowMillis) const {
    return attemptInFlight_ &&
           nowMillis - attemptStartedAt_ >= kAttemptTimeoutMillis;
}

bool WifiFailover::initialProfilesExhausted() const {
    return initialProfilesExhausted_;
}

WifiPublicStatus WifiFailover::status(bool connected) const {
    if (connected) {
        const WifiNetwork network = active_.value_or(target_);
        return network == WifiNetwork::Primary
                   ? WifiPublicStatus::ConnectedToPrimary
                   : WifiPublicStatus::ConnectedToBackup;
    }
    if (attemptInFlight_) {
        return target_ == WifiNetwork::Primary
                   ? WifiPublicStatus::ConnectingToPrimary
                   : WifiPublicStatus::ConnectingToBackup;
    }
    return target_ == WifiNetwork::Primary
               ? WifiPublicStatus::WaitingForPrimary
               : WifiPublicStatus::WaitingForBackup;
}

WifiNetwork WifiFailover::otherNetwork(WifiNetwork network) {
    return network == WifiNetwork::Primary ? WifiNetwork::Backup
                                           : WifiNetwork::Primary;
}

const char* wifiPublicStatusText(WifiPublicStatus status) {
    switch (status) {
        case WifiPublicStatus::WaitingForPrimary:
            return "Waiting for primary";
        case WifiPublicStatus::ConnectingToPrimary:
            return "Connecting to primary";
        case WifiPublicStatus::ConnectedToPrimary:
            return "Connected to primary";
        case WifiPublicStatus::WaitingForBackup:
            return "Waiting for backup";
        case WifiPublicStatus::ConnectingToBackup:
            return "Connecting to backup";
        case WifiPublicStatus::ConnectedToBackup:
            return "Connected to backup";
    }
    return "Network status unavailable";
}
