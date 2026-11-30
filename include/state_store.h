#pragma once

#include "flow_monitor.h"

#include <filesystem>

PersistedState loadState(const std::filesystem::path& file);
void saveStateAtomically(const std::filesystem::path& file,
                         const PersistedState& state);
