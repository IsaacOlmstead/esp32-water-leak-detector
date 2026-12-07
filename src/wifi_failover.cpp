#include "wifi_failover.h"

#include <array>

namespace {
constexpr std::array<std::uint32_t, 3> kBackoffMillis = {
    2000, 5000, 15000};
}

std::optional<WifiNetwork> WifiFailover::poll(std::uint32_t nowMillis,
                                              bool connected) {
    if (connected) {
        if (attemptInFlight_) {
            active_ = target_;
        }
        attemptInFlight_ = false;
        attemptsOnTarget_ = 0;
        backoffIndex_ = 0;
        wasConnected_ = true;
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
        backoffIndex_ = 0;
        nextAttemptAt_ = nowMillis + kBackoffMillis[0];
    }

    if (attemptInFlight_) {
        if (nowMillis - attemptStartedAt_ < kAttemptTimeoutMillis) {
            return std::nullopt;
        }
        failAttempt(nowMillis);
    }
    if (static_cast<std::int32_t>(nowMillis - nextAttemptAt_) < 0) {
        return std::nullopt;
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

    std::uint32_t backoff = 0;
    if (attemptsOnTarget_ >= kAttemptsPerNetwork) {
        if (target_ == WifiNetwork::Backup) {
            initialProfilesExhausted_ = true;
        }
        target_ = otherNetwork(target_);
        attemptsOnTarget_ = 0;
        backoff = kBackoffMillis.back();
        backoffIndex_ = 0;
    } else {
        const auto index =
            backoffIndex_ < kBackoffMillis.size()
                ? backoffIndex_
                : static_cast<std::uint8_t>(kBackoffMillis.size() - 1);
        backoff = kBackoffMillis[index];
        if (backoffIndex_ < kBackoffMillis.size() - 1) {
            ++backoffIndex_;
        }
    }
    nextAttemptAt_ = nowMillis + backoff;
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
