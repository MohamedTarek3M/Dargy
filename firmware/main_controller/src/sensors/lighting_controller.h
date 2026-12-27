#pragma once

#include "../config/app_config.h"

#include <cstdint>

namespace dargy {

// Controls the two IRLZ44Z MOSFET banks (2x 6 white LEDs) with auto-timeout
// and manual override support. Works identically in native tests and on ESP32 LEDC.
class LightingController {
public:
    LightingController(int8_t pin1, int8_t pin2);

    void begin();
    void syncConfig(const LightingConfig& cfg);

    void onDrawerOpened(uint64_t now_ms);
    void onDrawerClosed(uint64_t now_ms);
    void setManual(bool on, uint8_t brightness, uint64_t now_ms);
    void tick(uint64_t now_ms);

    bool isOn() const { return active_ && brightness_ > 0; }
    uint8_t brightness() const { return active_ ? brightness_ : 0; }
    bool isManualOverride() const { return manual_override_; }

private:
    int8_t pin1_;
    int8_t pin2_;
    LightingConfig cfg_;
    bool active_ = false;
    uint8_t brightness_ = 0;
    bool manual_override_ = false;
    uint64_t turned_on_ms_ = 0;
    uint64_t close_grace_until_ms_ = 0;
    bool hw_initialized_ = false;

    void applyOutput();
};

}  // namespace dargy
