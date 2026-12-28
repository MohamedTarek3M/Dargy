#include "wifi_manager.h"

#ifdef ARDUINO

#include <ESPmDNS.h>
#include <WiFi.h>

#if __has_include("../config/secrets.h")
#include "../config/secrets.h"
#endif

namespace dargy {

namespace {
constexpr uint32_t STA_BOOT_TIMEOUT_MS = 15000;
constexpr uint32_t MAX_BACKOFF_MS      = 60000;

struct KnownWifi {
    const char* ssid;
    const char* pass;
    const char* static_ip;
    const char* gateway;
    const char* subnet;
    bool is_hotspot;
};

#ifdef DARGY_KNOWN_WIFIS
constexpr KnownWifi kKnownWifis[] = DARGY_KNOWN_WIFIS;
constexpr size_t kKnownWifiCount = sizeof(kKnownWifis) / sizeof(kKnownWifis[0]);
#else
constexpr KnownWifi kKnownWifis[] = {};
constexpr size_t kKnownWifiCount = 0;
#endif
}  // namespace

WiFiManager::WiFiManager(ConfigManager& cfg) : cfg_(cfg) {}

bool WiFiManager::hasStaCredentials() const {
    return !cfg_.config().network.sta_ssid.empty() || kKnownWifiCount > 0;
}

void WiFiManager::currentStaCredentials(const char*& out_ssid, const char*& out_pass,
                                        const char*& out_static_ip, const char*& out_gateway,
                                        const char*& out_subnet, bool& out_is_hotspot) const {
    const auto& net = cfg_.config().network;
    if (!net.sta_ssid.empty()) {
        out_ssid = net.sta_ssid.c_str();
        out_pass = net.sta_pass.c_str();
        out_static_ip = net.use_static_ip ? net.static_ip.c_str() : "";
        out_gateway = net.gateway.c_str();
        out_subnet = net.subnet.empty() ? "255.255.255.0" : net.subnet.c_str();
        out_is_hotspot = (net.gateway == "172.16.147.1");
        return;
    }
    if (kKnownWifiCount > 0) {
        size_t idx = known_wifi_index_ % kKnownWifiCount;
        out_ssid = kKnownWifis[idx].ssid;
        out_pass = kKnownWifis[idx].pass;
        out_static_ip = net.use_static_ip ? kKnownWifis[idx].static_ip : "";
        out_gateway = kKnownWifis[idx].gateway;
        out_subnet = kKnownWifis[idx].subnet;
        out_is_hotspot = kKnownWifis[idx].is_hotspot;
        return;
    }
    out_ssid = "";
    out_pass = "";
    out_static_ip = "";
    out_gateway = "";
    out_subnet = "255.255.255.0";
    out_is_hotspot = false;
}

void WiFiManager::applyStaIpConfig(const char* static_ip, const char* gateway, const char* subnet) {
    using_static_ip_ = false;
    if (static_ip && static_ip[0] != '\0' && gateway && gateway[0] != '\0') {
        IPAddress lip, gw, sn;
        if (lip.fromString(static_ip) &&
            gw.fromString(gateway) &&
            sn.fromString((subnet && subnet[0] != '\0') ? subnet : "255.255.255.0")) {
            if (WiFi.config(lip, gw, sn, gw)) {
                using_static_ip_ = true;
                static_ip_tried_ = true;
                Serial.printf("[WiFi] Applying static IP %s (gw %s)\n",
                              lip.toString().c_str(), gw.toString().c_str());
                return;
            }
        }
    }
    // Always reset to DHCP when switching to a router/network without a static IP
    WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
}

void WiFiManager::advanceKnownWifi() {
    if (cfg_.config().network.sta_ssid.empty() && kKnownWifiCount > 1) {
        known_wifi_index_ = (known_wifi_index_ + 1) % kKnownWifiCount;
    }
}

void WiFiManager::begin() {
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.setSleep(false);
    reconfigure();
}

void WiFiManager::reconfigure() {
    mdns_started_ = false;
    MDNS.end();
    WiFi.disconnect(true);
    WiFi.softAPdisconnect(true);
    ap_active_ = false;
    sta_attempted_ = false;
    static_ip_tried_ = false;
    using_static_ip_ = false;
    backoff_ms_ = 10000;
    known_wifi_index_ = 0;

    const auto& net = cfg_.config().network;
    if (net.mode == WifiMode::AP || !hasStaCredentials()) {
        WiFi.mode(WIFI_AP);
        startAp();
        startMdns();
        return;
    }

    if (net.mode == WifiMode::AP_STA) {
        WiFi.mode(WIFI_AP_STA);
        startAp();
        startSta();
        return;
    }

    // STA mode (falls back temporarily to AP_STA if router is unreachable)
    WiFi.mode(WIFI_STA);
    startSta();
}

void WiFiManager::startAp() {
    const auto& net = cfg_.config().network;
    const char* ap_pass = net.ap_pass.c_str();
#ifdef DARGY_DEFAULT_AP_PASS
    if (net.ap_pass.empty()) {
        ap_pass = DARGY_DEFAULT_AP_PASS;
    }
#endif
    bool ok = (!ap_pass || ap_pass[0] == '\0')
                  ? WiFi.softAP(net.ap_ssid.c_str())
                  : WiFi.softAP(net.ap_ssid.c_str(), ap_pass);
    ap_active_ = ok;
    Serial.printf("[WiFi] SoftAP %s (%s, %s) IP=%s\n",
                  ok ? "started" : "failed",
                  net.ap_ssid.c_str(),
                  (!ap_pass || ap_pass[0] == '\0') ? "open" : "WPA2",
                  WiFi.softAPIP().toString().c_str());
}

void WiFiManager::stopAp() {
    if (!ap_active_) return;
    WiFi.softAPdisconnect(true);
    ap_active_ = false;
}

void WiFiManager::startSta() {
    if (!hasStaCredentials()) return;
    const char* ssid = "";
    const char* pass = "";
    const char* static_ip = "";
    const char* gateway = "";
    const char* subnet = "";
    bool is_hotspot = false;
    currentStaCredentials(ssid, pass, static_ip, gateway, subnet, is_hotspot);
    if (!ssid || ssid[0] == '\0') return;
    sta_attempted_ = true;
    sta_connect_started_ms_ = millis();
    last_sta_retry_ms_ = sta_connect_started_ms_;

    applyStaIpConfig(static_ip, gateway, subnet);
    Serial.printf("[WiFi] Connecting STA to '%s' (%s, gw=%s)...\n",
                  ssid, is_hotspot ? "hotspot" : "router", gateway);
    WiFi.begin(ssid, pass);
}

void WiFiManager::startMdns() {
    if (mdns_started_) return;
    const auto& host = cfg_.config().network.mdns_host;
    if (MDNS.begin(host.c_str())) {
        MDNS.addService("http", "tcp", 80);
        MDNS.addService("ws", "tcp", 81);
        mdns_started_ = true;
        Serial.printf("[WiFi] mDNS started: http://%s.local\n", host.c_str());
    }
}

void WiFiManager::loop() {
    const auto& net = cfg_.config().network;
    uint32_t now = millis();

    if (net.mode == WifiMode::AP || !hasStaCredentials()) {
        return;
    }

    if (WiFi.status() == WL_CONNECTED) {
        if (!mdns_started_) {
            startMdns();
            Serial.printf("[WiFi] STA connected IP=%s RSSI=%d\n",
                          WiFi.localIP().toString().c_str(), WiFi.RSSI());
        }
        backoff_ms_ = 10000;
        // If configured strictly STA and fallback AP was temporarily enabled, tear it down cleanly
        if (net.mode == WifiMode::STA && ap_active_) {
            stopAp();
            WiFi.mode(WIFI_STA);
        }
        return;
    }

    mdns_started_ = false;

    // Fallback to AP+STA if STA failed during boot window in STA-only mode
    if (net.mode == WifiMode::STA && sta_attempted_ && !ap_active_ &&
        (now - sta_connect_started_ms_ > STA_BOOT_TIMEOUT_MS)) {
        Serial.println("[WiFi] STA timeout -> enabling fallback SoftAP");
        WiFi.mode(WIFI_AP_STA);
        startAp();
        startMdns();
    }

    // Periodic non-blocking STA reconnect with exponential backoff (and automatic DHCP fallback
    // if the configured hotspot static IP does not match the current router subnet).
    if (now - last_sta_retry_ms_ >= backoff_ms_) {
        last_sta_retry_ms_ = now;
        backoff_ms_ = (backoff_ms_ < MAX_BACKOFF_MS) ? (backoff_ms_ * 2) : MAX_BACKOFF_MS;
        if (backoff_ms_ > MAX_BACKOFF_MS) backoff_ms_ = MAX_BACKOFF_MS;
        WiFi.disconnect();
        if (using_static_ip_) {
            Serial.println("[WiFi] Static IP did not connect -> falling back to DHCP");
            using_static_ip_ = false;
            WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
        }
        advanceKnownWifi();
        const char* ssid = "";
        const char* pass = "";
        const char* static_ip = "";
        const char* gateway = "";
        const char* subnet = "";
        bool is_hotspot = false;
        currentStaCredentials(ssid, pass, static_ip, gateway, subnet, is_hotspot);
        if (ssid && ssid[0] != '\0') {
            applyStaIpConfig(static_ip, gateway, subnet);
            Serial.printf("[WiFi] Retrying STA '%s' (%s, gw=%s)...\n",
                          ssid, is_hotspot ? "hotspot" : "router", gateway);
            WiFi.begin(ssid, pass);
        }
    }
}

bool WiFiManager::isStaConnected() const {
    return WiFi.status() == WL_CONNECTED;
}

String WiFiManager::activeIp() const {
    if (isStaConnected()) return WiFi.localIP().toString();
    if (ap_active_) return WiFi.softAPIP().toString();
    return "0.0.0.0";
}

int32_t WiFiManager::rssi() const {
    return isStaConnected() ? WiFi.RSSI() : 0;
}

String WiFiManager::modeString() const {
    return String(wifiModeToString(cfg_.config().network.mode));
}

}  // namespace dargy

#endif
