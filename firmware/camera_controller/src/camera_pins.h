#pragma once

#include <stdint.h>

namespace dargy_cam {

// =============================================================================
// Dargy Camera Controller — AI-Thinker ESP32-CAM + 160° Wide-Angle OV2640
// =============================================================================

constexpr const char* CAM_FIRMWARE_VERSION = "0.2.0";
constexpr const char* DEFAULT_DEVICE_ID    = "dargy-cam-1";
constexpr const char* TARGET_DRAWER_ID     = "drawer-1";

// Fixed AI-Thinker ESP32-CAM OV2640 pin map (do not reassign)
namespace cam_pins {
constexpr int8_t PWDN  = 32;
constexpr int8_t RESET = -1;
constexpr int8_t XCLK  = 0;
constexpr int8_t SIOD  = 26;
constexpr int8_t SIOC  = 27;

constexpr int8_t Y9    = 35;
constexpr int8_t Y8    = 34;
constexpr int8_t Y7    = 39;
constexpr int8_t Y6    = 36;
constexpr int8_t Y5    = 21;
constexpr int8_t Y4    = 19;
constexpr int8_t Y3    = 18;
constexpr int8_t Y2    = 5;

constexpr int8_t VSYNC = 25;
constexpr int8_t HREF  = 23;
constexpr int8_t PCLK  = 22;

// Onboard indicators
constexpr int8_t FLASH_LED  = 4;   // Bright white flash (kept OFF by default)
constexpr int8_t STATUS_LED = 33;  // Red status LED (active LOW)
}  // namespace cam_pins

}  // namespace dargy_cam
