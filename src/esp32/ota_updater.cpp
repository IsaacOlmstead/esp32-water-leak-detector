#if !defined(ARDUINO_ARCH_ESP32)
#error "OTA updater must only be compiled for an ESP32 Arduino target"
#endif

#include <Arduino.h>
#include <HTTPClient.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/version.h>
#include <time.h>

#include "ota_updater.h"
#include "update_simulator.h"
#include "version.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <limits>
#include <string>

#if __has_include("ota_trust.h")
#include "ota_trust.h"
#else
#include "ota_trust.example.h"
#endif

#ifndef WATER_OTA_MANIFEST_URL
#define WATER_OTA_MANIFEST_URL \
    "https://github.com/IsaacOlmstead/esp32-water-leak-detector/releases/latest/download/esp32-c3-supermini.manifest"
#endif

#ifndef WATER_OTA_PUBLIC_KEY_PEM
#define WATER_OTA_PUBLIC_KEY_PEM ""
#endif

#ifndef WATER_OTA_ROOT_CA
#define WATER_OTA_ROOT_CA ""
#endif

#ifndef WATER_FIRMWARE_VERSION
#define WATER_FIRMWARE_VERSION "1.0.0"
#endif

namespace {
constexpr std::size_t kMaxManifestBytes = 4096;
constexpr std::size_t kMaxRedirects = 4;
constexpr std::uint32_t kUpdateCheckIntervalMs = 60U * 60U * 1000U;
constexpr char kBoardName[] = "esp32-c3-supermini";
std::atomic<OtaPublicStatus> publicStatus{OtaPublicStatus::Starting};
std::atomic<OtaPublicError> publicError{OtaPublicError::None};

OtaPublicError classifyError(const String& error) {
    if (error.indexOf("public key") >= 0 || error.indexOf("signature") >= 0 ||
        error.indexOf("manifest") >= 0 || error.indexOf("board") >= 0) {
        return OtaPublicError::ReleaseRejected;
    }
    if (error.indexOf("size") >= 0 || error.indexOf("partition") >= 0 ||
        error.indexOf("SHA-256") >= 0) {
        return OtaPublicError::ImageRejected;
    }
    if (error.indexOf("write") >= 0 || error.indexOf("flash") >= 0) {
        return OtaPublicError::FlashWrite;
    }
    if (error.indexOf("finaliz") >= 0 || error.indexOf("boot partition") >= 0) {
        return OtaPublicError::Finalize;
    }
    return OtaPublicError::Network;
}

void logOtaFailure(const char* operation, const String& error,
                   OtaPublicError issue) {
    setOtaStatus(OtaPublicStatus::Failed, issue);
    Serial.print(operation);
    Serial.println(error);
}

bool validHttpsUrl(const String& url) {
    if (!url.startsWith("https://")) {
        return false;
    }
    const int authorityStart = 8;
    const int authorityEnd = url.indexOf('/', authorityStart);
    const String authority = authorityEnd < 0
                                 ? url.substring(authorityStart)
                                 : url.substring(authorityStart, authorityEnd);
    return !authority.isEmpty() && authority.indexOf('@') < 0;
}

bool configureTls(WiFiClientSecure& client, String& error) {
    if (std::strlen(WATER_OTA_ROOT_CA) == 0) {
        error = "OTA CA certificate is not configured";
        return false;
    }
    client.setCACert(WATER_OTA_ROOT_CA);
    client.setTimeout(10);
    return true;
}

template <typename Handler>
bool httpsGet(const String& initialUrl, Handler handler, String& error) {
    String url = initialUrl;
    for (std::size_t redirect = 0; redirect <= kMaxRedirects; ++redirect) {
        if (!validHttpsUrl(url)) {
            error = "OTA URL or redirect is not HTTPS";
            return false;
        }

        WiFiClientSecure tls;
        if (!configureTls(tls, error)) {
            return false;
        }
        HTTPClient http;
        if (!http.begin(tls, url)) {
            error = "could not initialize HTTPS request";
            return false;
        }
        const char* responseHeaders[] = {"Location"};
        http.collectHeaders(responseHeaders, 1);
        http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
        http.setConnectTimeout(10000);
        http.setTimeout(15000);
        http.addHeader("Accept-Encoding", "identity");
        const int responseCode = http.GET();

        if (responseCode >= 300 && responseCode < 400) {
            const String location = http.header("Location");
            http.end();
            if (redirect == kMaxRedirects || !validHttpsUrl(location)) {
                error = "OTA HTTPS redirect rejected";
                return false;
            }
            url = location;
            continue;
        }
        if (responseCode != HTTP_CODE_OK) {
            http.end();
            error = "OTA server returned HTTP " + String(responseCode);
            return false;
        }

        const bool succeeded = handler(http, error);
        http.end();
        return succeeded;
    }
    error = "too many OTA redirects";
    return false;
}

bool readManifest(HTTPClient& http, String& body, String& error) {
    const int contentLength = http.getSize();
    if (contentLength > static_cast<int>(kMaxManifestBytes)) {
        error = "OTA manifest exceeds the size limit";
        return false;
    }
    WiFiClient* stream = http.getStreamPtr();
    if (stream == nullptr) {
        error = "OTA manifest response has no stream";
        return false;
    }

    body.reserve(contentLength > 0 ? contentLength : 512);
    std::array<char, 128> buffer{};
    const std::uint32_t startedAt = millis();
    while (millis() - startedAt < 20000U) {
        const int available = stream->available();
        if (available > 0) {
            const std::size_t room = kMaxManifestBytes - body.length();
            if (room == 0) {
                error = "OTA manifest exceeds the size limit";
                return false;
            }
            const std::size_t requested =
                std::min<std::size_t>(buffer.size(),
                                      std::min<std::size_t>(
                                          static_cast<std::size_t>(available),
                                          room));
            const std::size_t received =
                stream->readBytes(buffer.data(), requested);
            if (received == 0) {
                error = "OTA manifest stream ended unexpectedly";
                return false;
            }
            body.concat(buffer.data(), received);
            if (contentLength >= 0 &&
                body.length() == static_cast<std::size_t>(contentLength)) {
                break;
            }
        } else if (!http.connected()) {
            break;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (contentLength >= 0 &&
        body.length() != static_cast<std::size_t>(contentLength)) {
        error = "OTA manifest response was truncated";
        return false;
    }
    if (body.isEmpty()) {
        error = "OTA manifest is empty";
        return false;
    }
    return true;
}

bool decodeSignature(const std::string& hex,
                     std::array<unsigned char, 256>& signature,
                     std::size_t& signatureLength) {
    if (hex.empty() || hex.size() % 2 != 0 ||
        hex.size() > signature.size() * 2) {
        return false;
    }
    signatureLength = hex.size() / 2;
    for (std::size_t i = 0; i < signatureLength; ++i) {
        unsigned value = 0;
        for (std::size_t digit = 0; digit < 2; ++digit) {
            const unsigned char ch =
                static_cast<unsigned char>(hex[i * 2 + digit]);
            unsigned nibble = 0;
            if (ch >= '0' && ch <= '9') {
                nibble = ch - '0';
            } else if (ch >= 'a' && ch <= 'f') {
                nibble = ch - 'a' + 10;
            } else if (ch >= 'A' && ch <= 'F') {
                nibble = ch - 'A' + 10;
            } else {
                return false;
            }
            value = (value << 4) | nibble;
        }
        signature[i] = static_cast<unsigned char>(value);
    }
    return true;
}

bool verifyManifestSignature(const ReleaseManifest& manifest, String& error) {
    if (std::strlen(WATER_OTA_PUBLIC_KEY_PEM) == 0) {
        error = "OTA signing public key is not configured";
        return false;
    }
    std::array<unsigned char, 256> signature{};
    std::size_t signatureLength = 0;
    if (!decodeSignature(manifest.signature, signature, signatureLength)) {
        error = "OTA manifest signature is malformed";
        return false;
    }

    mbedtls_pk_context publicKey;
    mbedtls_pk_init(&publicKey);
    const int parseResult = mbedtls_pk_parse_public_key(
        &publicKey,
        reinterpret_cast<const unsigned char*>(WATER_OTA_PUBLIC_KEY_PEM),
        std::strlen(WATER_OTA_PUBLIC_KEY_PEM) + 1);
    const bool canVerifyEcdsa =
        parseResult == 0 &&
#if MBEDTLS_VERSION_MAJOR >= 4
        mbedtls_pk_can_do_psa(&publicKey,
                              MBEDTLS_PK_ALG_ECDSA(PSA_ALG_SHA_256),
                              PSA_KEY_USAGE_VERIFY_HASH);
#else
        mbedtls_pk_can_do(&publicKey, MBEDTLS_PK_ECDSA);
#endif
    if (!canVerifyEcdsa) {
        mbedtls_pk_free(&publicKey);
        error = "OTA public key must be a valid ECDSA PEM key";
        return false;
    }

    const std::string payload = manifestSignedPayload(manifest);
    std::array<unsigned char, 32> digest{};
    const mbedtls_md_info_t* hashInfo =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (hashInfo == nullptr) {
        mbedtls_pk_free(&publicKey);
        error = "SHA-256 is unavailable";
        return false;
    }
    const int hashResult = mbedtls_md(
        hashInfo,
        reinterpret_cast<const unsigned char*>(payload.data()), payload.size(),
        digest.data());
    const int verifyResult =
        hashResult == 0
            ? mbedtls_pk_verify(&publicKey, MBEDTLS_MD_SHA256, digest.data(),
                                digest.size(), signature.data(),
                                signatureLength)
            : hashResult;
    mbedtls_pk_free(&publicKey);
    if (verifyResult != 0) {
        error = "OTA manifest signature verification failed";
        return false;
    }
    return true;
}

bool readCurrentManifest(ReleaseManifest& manifest, String& error) {
    String body;
    const bool downloaded = httpsGet(
        WATER_OTA_MANIFEST_URL,
        [&body](HTTPClient& http, String& requestError) {
            return readManifest(http, body, requestError);
        },
        error);
    if (!downloaded) {
        return false;
    }
    try {
        const std::string manifestText(body.c_str(), body.length());
        manifest = parseReleaseManifest(manifestText);
    } catch (const std::exception&) {
        error = "OTA release manifest is invalid";
        return false;
    }
    if (manifest.boardName != kBoardName) {
        error = "OTA release is for a different board";
        return false;
    }
    if (!isNewerVersion(manifest.version, WATER_FIRMWARE_VERSION)) {
        error = "no newer OTA release";
        return false;
    }
    return verifyManifestSignature(manifest, error);
}

String firmwareUrlFromManifest(const ReleaseManifest& manifest, String& error) {
    const String manifestUrl = WATER_OTA_MANIFEST_URL;
    const int slash = manifestUrl.lastIndexOf('/');
    if (slash < 8 || !validHttpsUrl(manifestUrl)) {
        error = "OTA manifest URL is invalid";
        return {};
    }
    return manifestUrl.substring(0, slash + 1) +
           String(manifest.firmwareFilename.c_str());
}

bool streamFirmware(const ReleaseManifest& manifest, const String& firmwareUrl,
                    String& error) {
    if (manifest.size == 0 ||
        manifest.size > std::numeric_limits<std::size_t>::max()) {
        error = "OTA firmware size is invalid";
        return false;
    }
    const esp_partition_t* runningPartition = esp_ota_get_running_partition();
    const esp_partition_t* targetPartition =
        esp_ota_get_next_update_partition(nullptr);
    if (runningPartition == nullptr || targetPartition == nullptr ||
        targetPartition->address == runningPartition->address ||
        targetPartition->type != ESP_PARTITION_TYPE_APP ||
        (targetPartition->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0 &&
         targetPartition->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_1)) {
        error = "OTA target partition is unavailable or incompatible";
        return false;
    }
    if (manifest.size > targetPartition->size) {
        error = "OTA firmware exceeds the target partition size";
        return false;
    }
    return httpsGet(
        firmwareUrl,
        [&manifest, runningPartition,
         targetPartition](HTTPClient& http, String& requestError) {
            const int contentLength = http.getSize();
            if (contentLength < 0 ||
                static_cast<std::uint64_t>(contentLength) != manifest.size) {
                requestError = "OTA firmware size differs from the manifest";
                return false;
            }
            WiFiClient* stream = http.getStreamPtr();
            if (stream == nullptr) {
                requestError = "OTA firmware response has no stream";
                return false;
            }
            if (!Update.begin(static_cast<std::size_t>(manifest.size), U_FLASH)) {
                requestError = "OTA partition is too small or unavailable";
                return false;
            }

            mbedtls_md_context_t hash;
            mbedtls_md_init(&hash);
            const mbedtls_md_info_t* hashInfo =
                mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
            int hashResult = hashInfo == nullptr
                                 ? -1
                                 : mbedtls_md_setup(&hash, hashInfo, 0);
            if (hashResult == 0) {
                hashResult = mbedtls_md_starts(&hash);
            }
            if (hashResult != 0) {
                mbedtls_md_free(&hash);
                Update.abort();
                requestError = "could not initialize firmware hash";
                return false;
            }

            std::array<std::uint8_t, 1024> buffer{};
            std::uint64_t receivedTotal = 0;
            const std::uint32_t startedAt = millis();
            while (receivedTotal < manifest.size &&
                   millis() - startedAt < 30U * 60U * 1000U) {
                const int available = stream->available();
                if (available <= 0) {
                    if (!http.connected()) {
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(5));
                    continue;
                }
                const std::size_t remaining =
                    static_cast<std::size_t>(manifest.size - receivedTotal);
                const std::size_t requested =
                    std::min<std::size_t>(buffer.size(),
                                          std::min<std::size_t>(
                                              available, remaining));
                const std::size_t received =
                    stream->readBytes(buffer.data(), requested);
                if (received == 0) {
                    mbedtls_md_free(&hash);
                    Update.abort();
                    requestError = "OTA firmware transfer failed";
                    return false;
                }
                if (mbedtls_md_update(&hash, buffer.data(), received) != 0) {
                    mbedtls_md_free(&hash);
                    Update.abort();
                    requestError = "OTA firmware hash update failed";
                    return false;
                }
                if (Update.write(buffer.data(), received) != received) {
                    mbedtls_md_free(&hash);
                    Update.abort();
                    requestError = "OTA firmware flash write failed";
                    return false;
                }
                receivedTotal += received;
            }

            std::array<unsigned char, 32> digest{};
            const bool digestReady =
                receivedTotal == manifest.size &&
                mbedtls_md_finish(&hash, digest.data()) == 0;
            mbedtls_md_free(&hash);
            if (!digestReady) {
                Update.abort();
                requestError = "OTA firmware transfer was incomplete";
                return false;
            }

            static constexpr char hex[] = "0123456789abcdef";
            std::string actualHash;
            actualHash.reserve(digest.size() * 2);
            for (const unsigned char byte : digest) {
                actualHash += hex[byte >> 4];
                actualHash += hex[byte & 0x0f];
            }
            std::string expectedHash = manifest.sha256;
            std::transform(expectedHash.begin(), expectedHash.end(),
                           expectedHash.begin(), [](unsigned char ch) {
                               return static_cast<char>(std::tolower(ch));
                           });
            if (actualHash != expectedHash) {
                Update.abort();
                requestError = "OTA firmware SHA-256 mismatch";
                return false;
            }
            setOtaStatus(OtaPublicStatus::Installing);
            if (!Update.end() || !Update.isFinished()) {
                Update.abort();
                requestError = "OTA firmware could not be finalized";
                if (esp_ota_set_boot_partition(runningPartition) != ESP_OK) {
                    requestError +=
                        "; restoring the running partition failed";
                }
                return false;
            }
            const esp_partition_t* bootPartition = esp_ota_get_boot_partition();
            if (bootPartition == nullptr ||
                bootPartition->address != targetPartition->address) {
                const esp_err_t restoreResult =
                    esp_ota_set_boot_partition(runningPartition);
                requestError = "OTA boot partition selection failed";
                if (restoreResult != ESP_OK) {
                    requestError += "; restoring the running partition failed";
                }
                return false;
            }
            return true;
        },
        error);
}

void synchronizeClock() {
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    const std::uint32_t startedAt = millis();
    while (time(nullptr) < 1700000000 && millis() - startedAt < 60000U) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void checkAndInstallUpdate() {
    setOtaStatus(OtaPublicStatus::Checking);
    if (std::strlen(WATER_OTA_PUBLIC_KEY_PEM) == 0) {
        logOtaFailure(
            "OTA disabled: ",
            "configure the release signing public key in the local trust header",
            OtaPublicError::Configuration);
        return;
    }
    if (std::strlen(WATER_OTA_ROOT_CA) == 0) {
        logOtaFailure("OTA disabled: ",
                      "configure an HTTPS root CA in the local trust header",
                      OtaPublicError::Configuration);
        return;
    }

    synchronizeClock();
    if (time(nullptr) < 1700000000) {
        logOtaFailure("OTA deferred: ", "trusted time is unavailable",
                      OtaPublicError::Time);
        return;
    }

    ReleaseManifest manifest;
    String error;
    if (!readCurrentManifest(manifest, error)) {
        if (error == "no newer OTA release") {
            setOtaStatus(OtaPublicStatus::UpToDate);
        } else {
            logOtaFailure("OTA check failed: ", error, classifyError(error));
        }
        return;
    }
    const String firmwareUrl = firmwareUrlFromManifest(manifest, error);
    if (firmwareUrl.isEmpty()) {
        logOtaFailure("OTA check failed: ", error, classifyError(error));
        return;
    }
    Serial.print("Installing signed firmware version ");
    Serial.println(manifest.version.c_str());
    setOtaStatus(OtaPublicStatus::Downloading);
    if (!streamFirmware(manifest, firmwareUrl, error)) {
        logOtaFailure("OTA install failed: ", error, classifyError(error));
        return;
    }
    const esp_partition_t* runningPartition = esp_ota_get_running_partition();
    Serial.println("OTA image verified; restarting");
    setOtaStatus(OtaPublicStatus::Restarting);
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP.restart();
    const esp_err_t restoreResult =
        runningPartition == nullptr
            ? ESP_ERR_NOT_FOUND
            : esp_ota_set_boot_partition(runningPartition);
    if (restoreResult != ESP_OK) {
        Serial.printf("OTA restart and boot-partition restore failed: %s\n",
                      esp_err_to_name(restoreResult));
    }
    logOtaFailure("OTA restart failed: ", "restart request returned",
                  OtaPublicError::Restart);
}

void otaTask(void*) {
    for (;;) {
        if (WiFi.status() == WL_CONNECTED) {
            checkAndInstallUpdate();
            vTaskDelay(pdMS_TO_TICKS(kUpdateCheckIntervalMs));
        } else {
            setOtaStatus(OtaPublicStatus::WaitingForWifi,
                         OtaPublicError::Network);
            vTaskDelay(pdMS_TO_TICKS(10000));
        }
    }
}
}  // namespace

bool startOtaUpdater() {
    if (xTaskCreate(otaTask, "water-ota", 8192, nullptr, 1, nullptr) != pdPASS) {
        Serial.println("OTA updater task could not start");
        setOtaStatus(OtaPublicStatus::Failed, OtaPublicError::ServiceStart);
        return false;
    }
    return true;
}

OtaStatusSnapshot otaStatusSnapshot() {
    return {publicStatus.load(std::memory_order_relaxed),
            publicError.load(std::memory_order_relaxed)};
}

const char* otaStatusText(OtaPublicStatus status) {
    switch (status) {
        case OtaPublicStatus::Starting: return "Starting";
        case OtaPublicStatus::Ready: return "Ready";
        case OtaPublicStatus::WaitingForWifi: return "Waiting for Wi-Fi";
        case OtaPublicStatus::Checking: return "Checking for updates";
        case OtaPublicStatus::UpToDate: return "Up to date";
        case OtaPublicStatus::Downloading: return "Downloading update";
        case OtaPublicStatus::Installing: return "Verifying and installing";
        case OtaPublicStatus::Restarting: return "Restarting to apply update";
        case OtaPublicStatus::Validating: return "Validating new firmware";
        case OtaPublicStatus::Confirmed: return "Update confirmed";
        case OtaPublicStatus::RolledBack: return "Rolled back";
        case OtaPublicStatus::Failed: return "Update failed";
    }
    return "Unknown";
}

const char* otaErrorText(OtaPublicError error) {
    switch (error) {
        case OtaPublicError::None: return "";
        case OtaPublicError::Configuration:
            return "Configure OTA trust settings locally.";
        case OtaPublicError::Network:
            return "Check Wi-Fi and HTTPS access.";
        case OtaPublicError::Time:
            return "Check network time synchronization.";
        case OtaPublicError::ReleaseRejected:
            return "Release signature or board/version metadata was rejected.";
        case OtaPublicError::ImageRejected:
            return "Image size/hash does not match the release or OTA slot.";
        case OtaPublicError::Transfer:
            return "Download interrupted; retry after network recovers.";
        case OtaPublicError::FlashWrite:
            return "Flash write failed; the running firmware remains active.";
        case OtaPublicError::Finalize:
            return "Update finalization failed; the running firmware remains active.";
        case OtaPublicError::Restart:
            return "Device could not restart to apply the update.";
        case OtaPublicError::BootValidation:
            return "Startup validation failed; the previous firmware was restored.";
        case OtaPublicError::ServiceStart:
            return "An essential firmware task failed to start.";
    }
    return "OTA status unavailable.";
}

void setOtaStatus(OtaPublicStatus status, OtaPublicError error) {
    publicError.store(error, std::memory_order_relaxed);
    publicStatus.store(status, std::memory_order_relaxed);
}
