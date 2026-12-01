#if !defined(ARDUINO_ARCH_ESP32)
#error "OTA updater must only be compiled for an ESP32 Arduino target"
#endif

#include <Arduino.h>
#include <HTTPClient.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <time.h>

#include "ota_updater.h"
#include "update_simulator.h"
#include "version.h"

#include <algorithm>
#include <array>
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
    if (parseResult != 0 ||
        !mbedtls_pk_can_do_psa(
            &publicKey, MBEDTLS_PK_ALG_ECDSA(PSA_ALG_SHA_256),
            PSA_KEY_USAGE_VERIFY_HASH)) {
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
    return httpsGet(
        firmwareUrl,
        [&manifest](HTTPClient& http, String& requestError) {
            const int contentLength = http.getSize();
            if (contentLength >= 0 &&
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
                if (received == 0 ||
                    mbedtls_md_update(&hash, buffer.data(), received) != 0 ||
                    Update.write(buffer.data(), received) != received) {
                    mbedtls_md_free(&hash);
                    Update.abort();
                    requestError = "OTA firmware transfer failed";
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
            if (!Update.end(true) || !Update.isFinished()) {
                Update.abort();
                requestError = "OTA firmware could not be finalized";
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
    if (std::strlen(WATER_OTA_PUBLIC_KEY_PEM) == 0) {
        Serial.println("OTA disabled: configure the release signing public key");
        return;
    }
    if (std::strlen(WATER_OTA_ROOT_CA) == 0) {
        Serial.println("OTA disabled: configure an HTTPS root CA");
        return;
    }

    synchronizeClock();
    if (time(nullptr) < 1700000000) {
        Serial.println("OTA deferred: trusted time is unavailable");
        return;
    }

    ReleaseManifest manifest;
    String error;
    if (!readCurrentManifest(manifest, error)) {
        if (error != "no newer OTA release") {
            Serial.print("OTA check failed: ");
            Serial.println(error);
        }
        return;
    }
    const String firmwareUrl = firmwareUrlFromManifest(manifest, error);
    if (firmwareUrl.isEmpty()) {
        Serial.print("OTA check failed: ");
        Serial.println(error);
        return;
    }
    Serial.print("Installing signed firmware version ");
    Serial.println(manifest.version.c_str());
    if (!streamFirmware(manifest, firmwareUrl, error)) {
        Serial.print("OTA install failed: ");
        Serial.println(error);
        return;
    }
    Serial.println("OTA image verified; restarting");
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP.restart();
}

void otaTask(void*) {
    for (;;) {
        if (WiFi.status() == WL_CONNECTED) {
            checkAndInstallUpdate();
            vTaskDelay(pdMS_TO_TICKS(kUpdateCheckIntervalMs));
        } else {
            vTaskDelay(pdMS_TO_TICKS(10000));
        }
    }
}
}  // namespace

void startOtaUpdater() {
    if (xTaskCreate(otaTask, "water-ota", 8192, nullptr, 1, nullptr) != pdPASS) {
        Serial.println("OTA updater task could not start");
    }
}
