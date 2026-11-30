#if !defined(ARDUINO_ARCH_ESP32)
#error "ESP32 adapters must only be compiled for an ESP32 Arduino target"
#endif

#include <Arduino.h>

#include "hardware_interfaces.h"
#include "settings_store.h"

#include <stdexcept>

class Esp32PulseCounter final : public PulseCounter {
public:
    bool begin(std::uint32_t) override {
        error_ = "UNVERIFIED: GPIO and signal-level configuration is required";
        return false;
    }

    std::uint64_t takePulseCount() override {
        return 0;
    }

    std::string lastError() const override {
        return error_;
    }

private:
    std::string error_ =
        "UNVERIFIED: flow sensor hardware adapter is not implemented";
};

class Esp32Clock final : public Clock {
public:
    std::uint64_t uptimeSeconds() const override {
        return static_cast<std::uint64_t>(millis() / 1000U);
    }

    std::optional<std::int64_t> utcTimeSeconds() const override {
        return std::nullopt;
    }
};

class Esp32Storage final : public Storage {
public:
    bool begin() override {
        error_ = "UNVERIFIED: SD module and SPI pins are not configured";
        return false;
    }

    bool append(const Measurement&) override {
        return false;
    }

    bool flush() override {
        return false;
    }

    std::string lastError() const override {
        return error_;
    }

private:
    std::string error_ = "UNVERIFIED: SD hardware adapter is not implemented";
};

class Esp32TimeSync final : public TimeSync {
public:
    void beginSynchronization() override {}

    std::optional<bool> pollSynchronization() override {
        return false;
    }
};

class Esp32SettingsStore final : public SettingsStore {
public:
    MonitorSettings load(const MonitorSettings&) const override {
        throw std::runtime_error(
            "UNVERIFIED: settings persistence adapter is not implemented");
    }

    void save(const MonitorSettings&) const override {
        throw std::runtime_error(
            "UNVERIFIED: settings persistence adapter is not implemented");
    }
};
