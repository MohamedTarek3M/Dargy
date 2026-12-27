#include "lighting_controller.h"

#include "../utils/math_util.h"

#ifdef ARDUINO
#include <Arduino.h>
#endif

namespace dargy {

namespace {
constexpr uint8_t LEDC_CH_1   = 0;
constexpr uint8_t LEDC_CH_2   = 1;
constexpr uint32_t LEDC_FREQ  = 5000;
constexpr uint8_t LEDC_RES    = 8;
}  // namespace

LightingController::LightingController(int8_t pin1, int8_t pin2)
    : pin1_(pin1), pin2_(pin2) {}

void LightingController::begin() {
#ifdef ARDUINO
    if (pin1_ >= 0) {
        ledcSetup(LEDC_CH_1, LEDC_FREQ, LEDC_RES);
        ledcAttachPin(pin1_, LEDC_CH_1);
        ledcWrite(LEDC_CH_1, 0);
    }
    if (pin2_ >= 0) {
        ledcSetup(LEDC_CH_2, LEDC_FREQ, LEDC_RES);
        ledcAttachPin(pin2_, LEDC_CH_2);
        ledcWrite(LEDC_CH_2, 0);
    }
#endif
    hw_initialized_ = true;
    applyOutput();
}

void LightingController::syncConfig(const LightingConfig& cfg) {
    cfg_ = cfg;
}

void LightingController::onDrawerOpened(uint64_t now_ms) {
    close_grace_until_ms_ = 0;
    if (!cfg_.auto_on_open) return;
    manual_override_ = false;
    active_ = cfg_.default_brightness > 0;
    brightness_ = cfg_.default_brightness;
    turned_on_ms_ = now_ms;
    applyOutput();
}

void LightingController::onDrawerClosed(uint64_t now_ms) {
    if (manual_override_) return;
    // Brief 1.5s grace window after close in case camera post-close check triggers
    close_grace_until_ms_ = now_ms + 1500ULL;
}

void LightingController::setManual(bool on, uint8_t brightness, uint64_t now_ms) {
    uint8_t clamped = clampVal<uint8_t>(brightness, 0, 100);
    manual_override_ = on && clamped > 0;
    active_ = on && clamped > 0;
    brightness_ = active_ ? clamped : 0;
    turned_on_ms_ = now_ms;
    close_grace_until_ms_ = 0;
    applyOutput();
}

void LightingController::tick(uint64_t now_ms) {
    if (!active_) return;

    if (close_grace_until_ms_ > 0 && now_ms >= close_grace_until_ms_ && !manual_override_) {
        active_ = false;
        brightness_ = 0;
        close_grace_until_ms_ = 0;
        applyOutput();
        return;
    }

    uint64_t timeout_ms = static_cast<uint64_t>(cfg_.timeout_s) * 1000ULL;
    if (timeout_ms > 0 && (now_ms - turned_on_ms_) >= timeout_ms) {
        active_ = false;
        brightness_ = 0;
        manual_override_ = false;
        close_grace_until_ms_ = 0;
        applyOutput();
    }
}

void LightingController::applyOutput() {
#ifdef ARDUINO
    if (!hw_initialized_) return;
    uint32_t duty = active_ ? static_cast<uint32_t>((brightness_ * 255U) / 100U) : 0U;
    if (pin1_ >= 0) ledcWrite(LEDC_CH_1, duty);
    if (pin2_ >= 0) ledcWrite(LEDC_CH_2, duty);
#else
    (void)hw_initialized_;
#endif
}

}  // namespace dargy
