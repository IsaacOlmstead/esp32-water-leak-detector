#pragma once

#include "hardware_interfaces.h"
#include "sd_csv_api.h"
#include "settings_store.h"

Clock& esp32Clock();
PulseCounter& esp32PulseCounter();
Storage& esp32Storage();
SettingsStore& esp32SettingsStore();
SdCsvRepository& esp32CsvStore();
