#pragma once

#include "flow_monitor.h"

#include <cstdint>
#include <optional>
#include <string>

class PulseCounter {
public:
    virtual ~PulseCounter() = default;
    virtual bool begin(std::uint32_t minimumPulseWidthMicros) = 0;
    virtual std::uint64_t takePulseCount() = 0;
    virtual std::string lastError() const = 0;
};

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::uint64_t uptimeSeconds() const = 0;
    virtual std::optional<std::int64_t> utcTimeSeconds() const = 0;
};

class Storage {
public:
    virtual ~Storage() = default;
    virtual bool begin() = 0;
    virtual bool append(const Measurement& measurement) = 0;
    virtual bool flush() = 0;
    virtual std::string lastError() const = 0;
};

class TimeSync {
public:
    virtual ~TimeSync() = default;
    virtual void beginSynchronization() = 0;
    virtual std::optional<bool> pollSynchronization() = 0;
};
