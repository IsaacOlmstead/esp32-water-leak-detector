#pragma once

#include "settings_store.h"

#include <filesystem>

class FileSettingsStore final : public SettingsStore {
public:
    explicit FileSettingsStore(std::filesystem::path file);

    MonitorSettings load(const MonitorSettings& defaults) const override;
    void save(const MonitorSettings& settings) const override;

private:
    std::filesystem::path file_;
};
