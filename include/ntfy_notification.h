#pragma once

#include "leak_detector.h"

#include <optional>
#include <string>

struct NtfyNotification {
    std::string url;
    std::string title;
    std::string body;
};

bool validNtfyTopic(const std::string& topic);
std::optional<NtfyNotification> ntfyNotificationForLeakEvent(
    const std::string& topic, LeakEvent event);
