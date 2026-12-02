#include "update_simulator.h"

#include "version.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace {
constexpr std::array<std::uint32_t, 64> kSha256Constants = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

std::uint32_t rotateRight(std::uint32_t value, unsigned amount) {
    return (value >> amount) | (value << (32 - amount));
}

std::string trim(const std::string& value) {
    const std::size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool safeFilename(const std::string& filename) {
    return !filename.empty() && filename != "." && filename != ".." &&
           std::all_of(filename.begin(), filename.end(), [](unsigned char ch) {
               return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                      (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                      ch == '-';
           });
}

bool validHash(const std::string& hash) {
    return hash.size() == 64 &&
           std::all_of(hash.begin(), hash.end(), [](unsigned char ch) {
               return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                      (ch >= 'A' && ch <= 'F');
           });
}
}  // namespace

ReleaseManifest parseReleaseManifest(const std::string& text) {
    ReleaseManifest manifest;
    std::unordered_set<std::string> seen;
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        const std::string cleanLine = trim(line);
        if (cleanLine.empty() || cleanLine.front() == '#') {
            continue;
        }
        const std::size_t separator = cleanLine.find('=');
        if (separator == std::string::npos) {
            throw std::invalid_argument("invalid release manifest line");
        }
        const std::string key = trim(cleanLine.substr(0, separator));
        const std::string value = trim(cleanLine.substr(separator + 1));
        if (!seen.insert(key).second) {
            throw std::invalid_argument("duplicate release manifest field: " +
                                        key);
        }
        if (key == "version") {
            manifest.version = value;
        } else if (key == "board_name") {
            manifest.boardName = value;
        } else if (key == "firmware_filename") {
            manifest.firmwareFilename = value;
        } else if (key == "size") {
            const auto parsed =
                std::from_chars(value.data(), value.data() + value.size(),
                                manifest.size);
            if (parsed.ec != std::errc{} ||
                parsed.ptr != value.data() + value.size()) {
                throw std::invalid_argument("invalid release size");
            }
        } else if (key == "sha256") {
            manifest.sha256 = value;
        } else if (key == "signature") {
            manifest.signature = value;
        } else {
            throw std::invalid_argument("unknown release manifest field: " +
                                        key);
        }
    }

    if (seen.size() != 6 || manifest.version.empty() ||
        manifest.boardName.empty() || !safeFilename(manifest.firmwareFilename) ||
        manifest.size == 0 || !validHash(manifest.sha256) ||
        manifest.signature.empty()) {
        throw std::invalid_argument("release manifest is incomplete or invalid");
    }
    (void)isNewerVersion(manifest.version, "0.0.0");
    return manifest;
}

std::string manifestSignedPayload(const ReleaseManifest& manifest) {
    std::ostringstream payload;
    payload << "version=" << manifest.version << '\n'
            << "board_name=" << manifest.boardName << '\n'
            << "firmware_filename=" << manifest.firmwareFilename << '\n'
            << "size=" << manifest.size << '\n'
            << "sha256=" << manifest.sha256;
    return payload.str();
}

std::string sha256Hex(const std::vector<std::uint8_t>& bytes) {
    std::vector<std::uint8_t> padded = bytes;
    const std::uint64_t bitLength =
        static_cast<std::uint64_t>(padded.size()) * 8;
    padded.push_back(0x80);
    while (padded.size() % 64 != 56) {
        padded.push_back(0);
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        padded.push_back(static_cast<std::uint8_t>(bitLength >> shift));
    }

    std::array<std::uint32_t, 8> hash = {0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                                         0xa54ff53a, 0x510e527f, 0x9b05688c,
                                         0x1f83d9ab, 0x5be0cd19};
    for (std::size_t offset = 0; offset < padded.size(); offset += 64) {
        std::array<std::uint32_t, 64> words{};
        for (std::size_t i = 0; i < 16; ++i) {
            const std::size_t index = offset + i * 4;
            words[i] = (static_cast<std::uint32_t>(padded[index]) << 24) |
                       (static_cast<std::uint32_t>(padded[index + 1]) << 16) |
                       (static_cast<std::uint32_t>(padded[index + 2]) << 8) |
                       static_cast<std::uint32_t>(padded[index + 3]);
        }
        for (std::size_t i = 16; i < words.size(); ++i) {
            const std::uint32_t s0 =
                rotateRight(words[i - 15], 7) ^
                rotateRight(words[i - 15], 18) ^ (words[i - 15] >> 3);
            const std::uint32_t s1 =
                rotateRight(words[i - 2], 17) ^
                rotateRight(words[i - 2], 19) ^ (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }

        auto a = hash[0];
        auto b = hash[1];
        auto c = hash[2];
        auto d = hash[3];
        auto e = hash[4];
        auto f = hash[5];
        auto g = hash[6];
        auto h = hash[7];
        for (std::size_t i = 0; i < words.size(); ++i) {
            const std::uint32_t sum1 =
                rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
            const std::uint32_t choice = (e & f) ^ (~e & g);
            const std::uint32_t temp1 =
                h + sum1 + choice + kSha256Constants[i] + words[i];
            const std::uint32_t sum0 =
                rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
            const std::uint32_t majority =
                (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sum0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        hash[0] += a;
        hash[1] += b;
        hash[2] += c;
        hash[3] += d;
        hash[4] += e;
        hash[5] += f;
        hash[6] += g;
        hash[7] += h;
    }

    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (const std::uint32_t word : hash) {
        output << std::setw(8) << word;
    }
    return output.str();
}

const char* updateStateName(UpdateState state) {
    switch (state) {
        case UpdateState::Idle:
            return "idle";
        case UpdateState::Checking:
            return "checking";
        case UpdateState::Downloading:
            return "downloading";
        case UpdateState::Verifying:
            return "verifying";
        case UpdateState::InstalledPendingConfirm:
            return "installed-pending-confirm";
        case UpdateState::Confirmed:
            return "confirmed";
        case UpdateState::RolledBack:
            return "rolled-back";
    }
    throw std::invalid_argument("unknown update state");
}

UpdateSimulator::UpdateSimulator(std::string boardName,
                               std::string currentVersion,
                               const SignatureVerifier& verifier,
                               std::uint64_t checkIntervalSeconds,
                               std::uint64_t confirmationSeconds,
                               std::size_t downloadChunkBytes,
                               std::uint64_t maximumFirmwareBytes)
    : boardName_(std::move(boardName)),
      currentVersion_(std::move(currentVersion)),
      verifier_(verifier),
      checkIntervalSeconds_(checkIntervalSeconds),
      confirmationSeconds_(confirmationSeconds),
      downloadChunkBytes_(downloadChunkBytes),
      maximumFirmwareBytes_(maximumFirmwareBytes) {
    if (boardName_.empty() || checkIntervalSeconds_ == 0 ||
        confirmationSeconds_ == 0 || downloadChunkBytes_ == 0 ||
        maximumFirmwareBytes_ == 0) {
        throw std::invalid_argument("invalid simulated update configuration");
    }
    (void)isNewerVersion(currentVersion_, "0.0.0");
}

void UpdateSimulator::configureRelease(
    std::string manifestText, std::vector<std::uint8_t> firmware,
    std::optional<std::size_t> interruptAfterBytes,
    SimulatedUpdateFailure failure) {
    manifestText_ = std::move(manifestText);
    releaseFirmware_ = std::move(firmware);
    interruptAfterBytes_ = interruptAfterBytes;
    injectedFailure_ = failure;
    manifest_.reset();
    downloadedFirmware_.clear();
    state_ = UpdateState::Idle;
    lastError_.clear();
    nextCheckSeconds_.reset();
    lastPendingTickSeconds_.reset();
    healthyLoopSeconds_ = 0;
}

void UpdateSimulator::reject(std::uint64_t simulatedSeconds,
                            std::string error) {
    state_ = UpdateState::Idle;
    lastError_ = std::move(error);
    nextCheckSeconds_ = simulatedSeconds + checkIntervalSeconds_;
    manifest_.reset();
    downloadedFirmware_.clear();
}

void UpdateSimulator::tick(std::uint64_t simulatedSeconds, bool wifiAvailable,
                           bool storageStarted, bool sensorStarted,
                           bool mainLoopRunning) {
    (void)storageStarted;
    switch (state_) {
        case UpdateState::Idle:
            if (nextCheckSeconds_.has_value() &&
                simulatedSeconds < *nextCheckSeconds_) {
                return;
            }
            nextCheckSeconds_ = simulatedSeconds + checkIntervalSeconds_;
            if (!wifiAvailable) {
                lastError_ = "Wi-Fi unavailable; update check deferred";
                return;
            }
            lastError_.clear();
            state_ = UpdateState::Checking;
            return;

        case UpdateState::Checking:
            if (!wifiAvailable) {
                reject(simulatedSeconds, "Wi-Fi unavailable during check");
                return;
            }
            try {
                manifest_ = parseReleaseManifest(manifestText_);
                if (manifest_->boardName != boardName_) {
                    reject(simulatedSeconds, "release is for a different board");
                    return;
                }
                if (!isNewerVersion(manifest_->version, currentVersion_)) {
                    reject(simulatedSeconds,
                           "release is not newer than the running firmware");
                    return;
                }
                if (manifest_->size > maximumFirmwareBytes_) {
                    reject(simulatedSeconds,
                           "firmware exceeds the target OTA partition size");
                    return;
                }
                if (releaseFirmware_.size() > manifest_->size) {
                    reject(simulatedSeconds,
                           "firmware download exceeds the manifest size");
                    return;
                }
                if (!verifier_.verify(manifestSignedPayload(*manifest_),
                                      manifest_->signature)) {
                    reject(simulatedSeconds,
                           "manifest signature verification failed");
                    return;
                }
            } catch (const std::exception& error) {
                reject(simulatedSeconds, error.what());
                return;
            }
            downloadedFirmware_.clear();
            state_ = UpdateState::Downloading;
            return;

        case UpdateState::Downloading: {
            if (!wifiAvailable) {
                reject(simulatedSeconds, "Wi-Fi lost during download");
                return;
            }
            if (interruptAfterBytes_.has_value() &&
                downloadedFirmware_.size() >= *interruptAfterBytes_) {
                reject(simulatedSeconds, "simulated download interrupted");
                return;
            }
            if (injectedFailure_ == SimulatedUpdateFailure::FlashWrite &&
                !downloadedFirmware_.empty()) {
                reject(simulatedSeconds, "simulated firmware flash write failed");
                return;
            }
            const std::size_t remaining =
                releaseFirmware_.size() - downloadedFirmware_.size();
            const std::size_t chunk =
                std::min(downloadChunkBytes_, remaining);
            if (chunk > 0) {
                downloadedFirmware_.insert(
                    downloadedFirmware_.end(),
                    releaseFirmware_.begin() +
                        static_cast<std::ptrdiff_t>(
                            downloadedFirmware_.size()),
                    releaseFirmware_.begin() +
                        static_cast<std::ptrdiff_t>(
                            downloadedFirmware_.size() + chunk));
            }
            if (downloadedFirmware_.size() == releaseFirmware_.size()) {
                state_ = UpdateState::Verifying;
            }
            return;
        }

        case UpdateState::Verifying:
            if (!manifest_.has_value()) {
                reject(simulatedSeconds, "release manifest was lost");
                return;
            }
            if (downloadedFirmware_.size() != manifest_->size) {
                reject(simulatedSeconds, "firmware size does not match manifest");
                return;
            }
            if (sha256Hex(downloadedFirmware_) != manifest_->sha256) {
                reject(simulatedSeconds, "firmware SHA-256 mismatch");
                return;
            }
            if (injectedFailure_ == SimulatedUpdateFailure::Finalize) {
                reject(simulatedSeconds, "simulated OTA finalization failed");
                return;
            }
            lastPendingTickSeconds_ = simulatedSeconds;
            healthyLoopSeconds_ = 0;
            state_ = UpdateState::InstalledPendingConfirm;
            return;

        case UpdateState::InstalledPendingConfirm:
            if (!sensorStarted) {
                state_ = UpdateState::RolledBack;
                lastError_ =
                    "sensor startup failed; simulated rollback selected";
                return;
            }
            if (lastPendingTickSeconds_.has_value() &&
                simulatedSeconds >= *lastPendingTickSeconds_ &&
                mainLoopRunning) {
                healthyLoopSeconds_ +=
                    simulatedSeconds - *lastPendingTickSeconds_;
            }
            lastPendingTickSeconds_ = simulatedSeconds;
            if (healthyLoopSeconds_ >= confirmationSeconds_) {
                currentVersion_ = manifest_->version;
                state_ = UpdateState::Confirmed;
            }
            return;

        case UpdateState::Confirmed:
        case UpdateState::RolledBack:
            return;
    }
}

UpdateState UpdateSimulator::state() const {
    return state_;
}

const std::string& UpdateSimulator::lastError() const {
    return lastError_;
}
