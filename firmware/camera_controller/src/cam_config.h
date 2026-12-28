#pragma once

#include <cstdint>
#include <string>

namespace dargy_cam {

struct CamRuntimeConfig {
    std::string wifi_ssid;
    std::string wifi_pass;
    std::string main_host = "172.16.147.12";  // Hotspot static Main IP (override via SET_CAM for AP 192.168.4.1 / LAN)
    uint16_t main_port = 80;
    bool use_static_ip = false;               // Optional static IP (e.g. 172.16.147.13) with DHCP fallback
    std::string static_ip;
    std::string gateway = "172.16.147.1";
    std::string subnet = "255.255.255.0";
    std::string device_id = "dargy-cam-1";
    std::string device_token;
    std::string drawer_id = "drawer-1";
    uint16_t settle_delay_ms = 450;
    uint8_t jpeg_quality = 12;
    std::string frame_size = "VGA";
    bool vflip = false;
    bool hmirror = false;
    bool use_flash_led = false;  // Keep GPIO 4 flash OFF by default; main drawer LEDs illuminate contents
};

}  // namespace dargy_cam
