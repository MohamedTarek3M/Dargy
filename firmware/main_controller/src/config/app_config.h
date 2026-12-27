#pragma once

#include <cstdint>
#include <string>

namespace dargy {

enum class WifiMode {
    STA,
    AP,
    AP_STA
};

inline const char* wifiModeToString(WifiMode mode) {
    switch (mode) {
        case WifiMode::STA: return "sta";
        case WifiMode::AP: return "ap";
        case WifiMode::AP_STA: return "ap_sta";
    }
    return "ap_sta";
}

inline WifiMode wifiModeFromString(const std::string& s) {
    if (s == "sta") return WifiMode::STA;
    if (s == "ap") return WifiMode::AP;
    return WifiMode::AP_STA;
}

struct NetworkConfig {
    WifiMode mode = WifiMode::AP_STA;
    std::string sta_ssid;
    std::string sta_pass;
    bool use_static_ip = true;                 // Uses hotspot static IP with automatic DHCP fallback
    std::string static_ip = "172.16.147.12";
    std::string gateway = "172.16.147.1";
    std::string subnet = "255.255.255.0";
    std::string ap_ssid = "Dargy-AP";
    std::string ap_pass;  // empty = open AP during initial setup unless configured
    std::string mdns_host = "dargy";
};

struct AuthConfig {
    bool dashboard_auth_enabled = false;
    std::string admin_token_hash;  // SHA-256 hex of dashboard PIN/token
    std::string cam_device_id = "dargy-cam-1";
    std::string cam_token;         // Provisioned device token (auto-generated if empty)
};

struct SensorConfig {
    float calibration_factor = 420.0f;  // raw units per gram (must be calibrated per physical load cell)
    int32_t tare_offset = 0;
    bool calibrated = false;
    uint64_t calibration_ts = 0;

    float ema_alpha = 0.30f;
    float stability_band_g = 0.50f;
    uint8_t stability_samples = 8;
    float deadband_g = 0.40f;
    float outlier_jump_g = 6000.0f;
    uint32_t disconnect_timeout_ms = 1500;
    bool reed_open_high = true;   // MC-31 N.O. + pull-up: HIGH = open, LOW = closed
    uint32_t reed_debounce_ms = 40;
    bool simulation_mode = false;
};

struct LightingConfig {
    bool auto_on_open = true;
    uint8_t default_brightness = 80;  // 0..100%
    uint16_t timeout_s = 120;
};

struct CameraConfig {
    bool capture_on_open = true;
    bool capture_on_close = true;
    uint16_t settle_delay_ms = 450;
    uint8_t jpeg_quality = 14;         // OV2640 10..63 (lower = higher quality)
    std::string frame_size = "VGA";    // VGA (640x480) or SVGA (800x600)
    bool external_cv_enabled = false;
    std::string external_cv_url;       // Optional off-device HTTP recognition endpoint
};

struct AppConfig {
    std::string device_name = "Dargy-01";
    NetworkConfig network;
    AuthConfig auth;
    SensorConfig sensor;
    LightingConfig lighting;
    CameraConfig camera;
};

}  // namespace dargy
