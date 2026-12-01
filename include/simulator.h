#pragma once

#include "flow_monitor.h"
#include "simulator_config.h"
#include "update_simulator.h"
#include "dashboard.h"

#include <cstddef>
#include <string>

struct SimulationResult {
    std::size_t sampleCount = 0;
    std::size_t leakAlertCount = 0;
    std::size_t leakAlertEndCount = 0;
    double minimumFlowRateLitersPerMinute = 0.0;
    double maximumFlowRateLitersPerMinute = 0.0;
    PersistedState finalState;
    bool storageAvailable = true;
    std::string storageError;
    bool persistenceAvailable = true;
    std::string persistenceError;
    UpdateState updateState = UpdateState::Idle;
    std::string updateError;
    DashboardStatus dashboardStatus;
    bool dashboardAvailable = true;
    std::string dashboardError;
};

SimulationResult runSimulation(const SimulatorConfig& config);
