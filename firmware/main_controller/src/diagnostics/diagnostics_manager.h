#pragma once

#include <cstdint>
#include <string>

namespace dargy {

struct SystemDiagnostics {
    uint64_t uptime_ms = 0;
    uint32_t free_heap = 0;
    uint32_t min_free_heap = 0;
    uint32_t max_alloc_heap = 0;
    uint64_t littlefs_total = 0;
    uint64_t littlefs_used = 0;
    int32_t wifi_rssi = 0;
    bool wifi_sta_connected = false;
    bool wifi_ap_active = false;
    std::string active_ip = "0.0.0.0";
    std::string wifi_mode = "ap_sta";
    std::string reset_reason = "power_on";
    uint32_t ws_clients = 0;
    uint32_t http_requests = 0;
    uint32_t last_error_code = 0;
    std::string last_error_msg;
};

}  // namespace dargy
