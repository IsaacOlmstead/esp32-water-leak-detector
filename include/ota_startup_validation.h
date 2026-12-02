#pragma once

constexpr bool otaStartupReady(bool networkTaskStarted,
                               bool networkTaskReady,
                               bool monitorTaskStarted,
                               bool monitoringCycleCompleted) {
    return networkTaskStarted && networkTaskReady && monitorTaskStarted &&
           monitoringCycleCompleted;
}
