#include "ntfy_notification.h"

#include <algorithm>
#include <stdexcept>

bool validNtfyTopic(const std::string& topic) {
    return !topic.empty() && topic.size() <= 64 &&
           std::all_of(topic.begin(), topic.end(), [](unsigned char ch) {
               return (ch >= 'a' && ch <= 'z') ||
                      (ch >= 'A' && ch <= 'Z') ||
                      (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
           });
}

std::optional<NtfyNotification> ntfyNotificationForLeakEvent(
    const std::string& topic, LeakEvent event) {
    if (event != LeakEvent::Started) {
        return std::nullopt;
    }
    if (!validNtfyTopic(topic)) {
        throw std::invalid_argument("ntfy topic must be 1-64 letters, numbers, - or _");
    }
    return NtfyNotification{
        "https://ntfy.sh/" + topic,
        "Barn water leak alert",
        "The configured sustained-flow threshold was met. Check the water system."};
}
