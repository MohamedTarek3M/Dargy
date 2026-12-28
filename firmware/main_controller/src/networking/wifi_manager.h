#pragma once

#include "../config/config_manager.h"

#ifdef ARDUINO

#include <Arduino.h>
#include <stdint.h>

namespace dargy {

class WiFiManager {
public:
    explicit WiFiManager(ConfigManager& cfg);

    void begin();
    void loop();
    void reconfigure();

    bool isStaConnected() const;
    bool isApActive() const { return ap_active_; }
    String activeIp() const;
    int32_t rssi() const;
    String modeString() const;

private:
    ConfigManager& cfg_;
    bool ap_active_ = false;
    bool mdns_started_ = false;
    bool sta_attempted_ = false;
    bool static_ip_tried_ = false;
    bool using_static_ip_ = false;
    uint32_t sta_connect_started_ms_ = 0;
    uint32_t last_sta_retry_ms_ = 0;
    uint32_t backoff_ms_ = 10000;
    size_t known_wifi_index_ = 0;

    bool hasStaCredentials() const;
    void currentStaCredentials(const char*& out_ssid, const char*& out_pass,
                               const char*& out_static_ip, const char*& out_gateway,
                               const char*& out_subnet, bool& out_is_hotspot) const;
    void advanceKnownWifi();
    void applyStaIpConfig(const char* static_ip, const char* gateway, const char* subnet);

    void startAp();
    void stopAp();
    void startSta();
    void startMdns();
};

}  // namespace dargy

#endif
