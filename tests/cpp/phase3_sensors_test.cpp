#include "config/app_config.h"
#include "sensors/lighting_controller.h"
#include "sensors/weight_processor.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <string>

using namespace dargy;

namespace {

void testMedianAndOutlierRejection() {
    SensorConfig cfg;
    cfg.calibration_factor = 400.0f;
    cfg.tare_offset = 10000;
    cfg.ema_alpha = 0.5f;
    cfg.stability_band_g = 0.5f;
    cfg.stability_samples = 5;
    cfg.outlier_jump_g = 3000.0f;

    WeightProcessor wp(cfg);

    // Feed 6 steady readings at 100g -> raw = 10000 + 400*100 = 50000
    for (uint64_t t = 100; t <= 600; t += 100) {
        wp.update(t, true, 50000);
    }
    assert(wp.snapshot().sensor_connected);
    assert(wp.snapshot().stable);
    assert(std::fabs(wp.snapshot().weight_g - 100.0f) < 0.2f);

    // Single huge EMI spike (+5000g) must be rejected cleanly and reset when reading returns
    wp.update(700, true, 10000 + 400 * 5100);
    assert(std::fabs(wp.snapshot().weight_g - 100.0f) < 0.5f);
    wp.update(800, true, 50000);
    assert(std::fabs(wp.snapshot().weight_g - 100.0f) < 0.5f);

    // Real heavy 3500g load persisting across samples must be accepted and converge via median + EMA
    for (uint64_t t = 900; t <= 1600; t += 100) {
        wp.update(t, true, 10000 + 400 * 3600);
    }
    assert(wp.snapshot().weight_g > 3000.0f);
}

void testTareAndCalibration() {
    SensorConfig cfg;
    cfg.calibration_factor = 100.0f;
    cfg.tare_offset = 0;
    cfg.ema_alpha = 1.0f;
    cfg.stability_samples = 4;

    WeightProcessor wp(cfg);

    // Empty tray steady around raw = 25000
    for (int i = 0; i < 5; ++i) {
        wp.update(static_cast<uint64_t>(100 + i * 100), true, 25000);
    }
    int32_t tare_out = 0;
    std::string err;
    assert(wp.tare(false, tare_out, err));
    assert(tare_out == 25000);

    // Place 500g mass -> raw rises to 25000 + 500*425 = 237500
    for (int i = 0; i < 5; ++i) {
        wp.update(static_cast<uint64_t>(700 + i * 100), true, 237500);
    }
    float factor = 0.0f;
    assert(wp.calibrate(500.0f, tare_out, factor, err));
    assert(std::fabs(factor - 425.0f) < 0.5f);
    assert(wp.snapshot().calibrated);

    // Verify weight now reads ~500.0g
    wp.update(1300, true, 237500);
    assert(std::fabs(wp.snapshot().weight_g - 500.0f) < 0.5f);

    // Attempting calibration with zero delta fails cleanly
    int32_t new_tare = 0;
    assert(wp.tare(false, new_tare, err));
    assert(!wp.calibrate(500.0f, new_tare, factor, err));
}

void testDisconnectAndInvalidAdcCodes() {
    SensorConfig cfg;
    cfg.disconnect_timeout_ms = 1500;
    WeightProcessor wp(cfg);

    wp.update(100, true, 50000);
    assert(wp.snapshot().sensor_connected);

    // No sample ready for > 1500 ms -> DISCONNECTED
    wp.update(1700, false, 0);
    assert(!wp.snapshot().sensor_connected);
    assert(wp.snapshot().health == SensorHealth::DISCONNECTED);

    // Recover once valid samples arrive
    wp.update(1800, true, 50000);
    assert(wp.snapshot().sensor_connected);

    // 3 consecutive saturated rail codes -> INVALID_READING
    wp.update(1900, true, 8388607);
    wp.update(2000, true, 8388607);
    wp.update(2100, true, 8388607);
    assert(!wp.snapshot().sensor_connected);
    assert(wp.snapshot().health == SensorHealth::INVALID_READING);
}

void testReedDebouncer() {
    // MC-31 N.O.: HIGH = open, LOW = closed
    ReedDebouncer rd(true, 40);
    rd.init(false, 0);
    assert(!rd.isDrawerOpen());

    // Brief 15ms glitch HIGH must be suppressed
    assert(!rd.update(true, 10));
    assert(!rd.update(true, 25));
    assert(!rd.update(false, 35));
    assert(!rd.isDrawerOpen());

    // Sustained HIGH for >= 40ms triggers OPEN edge once
    assert(!rd.update(true, 100));
    assert(!rd.update(true, 130));
    assert(rd.update(true, 145));
    assert(rd.isDrawerOpen());
    assert(!rd.update(true, 200));
}

void testLightingAutoAndTimeout() {
    LightingConfig lcfg;
    lcfg.auto_on_open = true;
    lcfg.default_brightness = 75;
    lcfg.timeout_s = 10;

    LightingController lc(13, 4);
    lc.syncConfig(lcfg);
    lc.begin();
    assert(!lc.isOn());

    lc.onDrawerOpened(1000);
    assert(lc.isOn());
    assert(lc.brightness() == 75);

    // Auto-timeout after 10s
    lc.tick(11000);
    assert(!lc.isOn());

    // Manual override stays on until timeout
    lc.setManual(true, 90, 12000);
    assert(lc.isOn() && lc.brightness() == 90);
    lc.onDrawerClosed(13000);
    lc.tick(15000);
    assert(lc.isOn());  // manual override ignores door close grace
    lc.tick(22500);
    assert(!lc.isOn()); // timeout reached
}

}  // namespace

int main() {
    testMedianAndOutlierRejection();
    testTareAndCalibration();
    testDisconnectAndInvalidAdcCodes();
    testReedDebouncer();
    testLightingAutoAndTimeout();
    std::cout << "ALL PHASE 3 C++ SENSOR TESTS PASSED\n";
    return 0;
}
