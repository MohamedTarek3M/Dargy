#include "sim_sensors.h"

#include "../utils/mini_json.h"

#include <algorithm>
#include <cmath>

namespace dargy {

SimSensorController::SimSensorController(const ConfigManager& cfg) : cfg_(cfg) {
    snap_.simulated = true;
    snap_.sensor_connected = true;
    snap_.health = SensorHealth::SIMULATED;
    snap_.calibrated = cfg_.config().sensor.calibrated;
}

void SimSensorController::tick(uint64_t now_ms) {
    if (now_ms - last_sample_ms_ < 100) return;  // 10 Hz simulated cadence
    last_sample_ms_ = now_ms;

    snap_.ts_ms = now_ms;
    snap_.simulated = true;
    snap_.calibrated = cfg_.config().sensor.calibrated;

    if (inject_disconnect_) {
        snap_.sensor_connected = false;
        snap_.stable = false;
        snap_.health = SensorHealth::DISCONNECTED;
        return;
    }

    snap_.sensor_connected = true;
    snap_.health = SensorHealth::SIMULATED;

    float jitter = inject_unstable_ ? (static_cast<float>((now_ms / 100) % 5) - 2.0f) * 1.4f : 0.0f;
    float current = snap_.weight_g + (target_weight_g_ - snap_.weight_g) * 0.6f + jitter;
    snap_.weight_g = std::round(current * 100.0f) / 100.0f;
    snap_.net_weight_g = snap_.weight_g;
    snap_.raw_reading = cfg_.config().sensor.tare_offset +
                        static_cast<int32_t>(std::lround(snap_.weight_g * cfg_.config().sensor.calibration_factor));
    snap_.filtered_raw = snap_.raw_reading;
    snap_.stable = !inject_unstable_ && std::fabs(target_weight_g_ - snap_.weight_g) <= 0.15f;

    WeightSample ws;
    ws.ts_ms = now_ms;
    ws.raw = snap_.raw_reading;
    ws.weight_g = snap_.weight_g;
    ws.stable = snap_.stable;
    history_.push_back(ws);
    if (history_.size() > 120) {
        history_.erase(history_.begin());
    }
}

bool SimSensorController::applySimStateJson(const std::string& body, std::string& err) {
    json::Value v;
    if (!json::parse(body, v, &err) || !v.isObject()) {
        if (err.empty()) err = "Invalid JSON object";
        return false;
    }
    if (v.has("weight_g")) {
        double w = v.getDouble("weight_g", 0.0);
        if (w < -500.0 || w > 5500.0) {
            err = "weight_g out of 5kg load cell bounds";
            return false;
        }
        target_weight_g_ = static_cast<float>(w);
    }
    if (v.has("drawer_open")) {
        snap_.drawer_open = v.getBool("drawer_open", false);
        snap_.reed_raw_high = cfg_.config().sensor.reed_open_high ? snap_.drawer_open : !snap_.drawer_open;
        snap_.last_door_change_ms = static_cast<uint32_t>(snap_.ts_ms);
    }
    if (v.has("sensor_connected")) {
        inject_disconnect_ = !v.getBool("sensor_connected", true);
    }
    if (v.has("unstable")) {
        inject_unstable_ = v.getBool("unstable", false);
    }
    return true;
}

bool SimSensorController::tare(bool force, int32_t& out_tare_offset, std::string& err) {
    if (inject_disconnect_ && !force) {
        err = "Simulated load cell disconnected";
        return false;
    }
    out_tare_offset = snap_.raw_reading;
    target_weight_g_ = 0.0f;
    snap_.weight_g = 0.0f;
    snap_.net_weight_g = 0.0f;
    return true;
}

bool SimSensorController::calibrate(float known_weight_g, float& out_factor, int32_t tare_offset, std::string& err) {
    if (inject_disconnect_) {
        err = "Simulated load cell disconnected";
        return false;
    }
    if (known_weight_g <= 0.5f) {
        err = "Invalid known weight";
        return false;
    }
    int32_t delta = snap_.raw_reading - tare_offset;
    if (std::abs(delta) < 10) {
        // In sim mode if user didn't add simulated weight first, apply synthetic realistic factor
        out_factor = 420.0f;
    } else {
        out_factor = static_cast<float>(delta) / known_weight_g;
    }
    return true;
}

void SimSensorController::setLighting(bool on, uint8_t brightness) {
    snap_.led_on = on && brightness > 0;
    snap_.led_brightness = on ? brightness : 0;
}

}  // namespace dargy
