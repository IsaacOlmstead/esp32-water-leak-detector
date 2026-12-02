#pragma once

#include <filesystem>
#include <string>

#include "dashboard_assets.h"

struct DashboardStatus {
    double flowRateLitersPerMinute = 0.0;
    double todayLiters = 0.0;
    double lifetimeLiters = 0.0;
    bool leakAlert = false;
    unsigned long long uptimeSeconds = 0;
    unsigned long long bootCount = 0;
    std::string firmwareVersion = "1.0.0";
    std::string sdStatus = "unavailable";
    std::string sdMessage;
    std::string sdError;
    std::string otaStatus = "not checked";
    std::string otaError;
    std::string lastUpdated;
};

struct DashboardRequest {
    std::string method;
    std::string path;
    std::string query;
};

struct DashboardResponse {
    int statusCode = 200;
    std::string contentType;
    std::string body;
};

class DashboardApi {
public:
    DashboardApi(std::filesystem::path csvDirectory, DashboardStatus status);

    std::string statusJson() const;
    std::string historyJson(const std::string& range) const;
    std::string dayJson(const std::string& date) const;
    DashboardResponse handle(const DashboardRequest& request) const;

private:
    std::filesystem::path csvDirectory_;
    DashboardStatus status_;
};
