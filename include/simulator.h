#pragma once

#include "flow_monitor.h"
#include "ntfy_notification.h"
#include "simulator_config.h"
#include "dashboard.h"

#include <cstddef>
#include <string>
#include <vector>

struct SimulationResult {
    std::size_t sampleCount = 0;
    std::size_t leakAlertCount = 0;
    std::size_t leakAlertEndCount = 0;
    std::vector<NtfyNotification> ntfyNotifications;
    double minimumFlowRateLitersPerMinute = 0.0;
    double maximumFlowRateLitersPerMinute = 0.0;
    PersistedState finalState;
    bool storageAvailable = true;
    std::string storageError;
    bool persistenceAvailable = true;
    std::string persistenceError;
    DashboardStatus dashboardStatus;
    bool dashboardAvailable = true;
    std::string dashboardError;
};

SimulationResult runSimulation(const SimulatorConfig& config);
