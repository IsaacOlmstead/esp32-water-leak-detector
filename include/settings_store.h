#pragma once

#include "config.h"

class SettingsStore {
public:
    virtual ~SettingsStore() = default;
    virtual MonitorSettings load(const MonitorSettings& defaults) const = 0;
    virtual void save(const MonitorSettings& settings) const = 0;
};
