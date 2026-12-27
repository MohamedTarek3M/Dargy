#pragma once

#include <cstdint>

namespace dargy {

enum class SensorHealth {
    OK,
    INITIALIZING,
    DISCONNECTED,
    INVALID_READING,
    CALIBRATING,
    SIMULATED
};

inline const char* sensorHealthToString(SensorHealth h) {
    switch (h) {
        case SensorHealth::OK: return "ok";
        case SensorHealth::INITIALIZING: return "initializing";
        case SensorHealth::DISCONNECTED: return "disconnected";
        case SensorHealth::INVALID_READING: return "invalid_reading";
        case SensorHealth::CALIBRATING: return "calibrating";
        case SensorHealth::SIMULATED: return "simulated";
    }
    return "unknown";
}

struct WeightSample {
    uint64_t ts_ms = 0;
    int32_t raw = 0;
    float weight_g = 0.0f;
    bool stable = false;
};

struct SensorSnapshot {
    uint64_t ts_ms = 0;
    int32_t raw_reading = 0;
    int32_t filtered_raw = 0;
    float weight_g = 0.0f;
    float tare_weight_g = 0.0f;
    float net_weight_g = 0.0f;
    bool stable = false;
    bool sensor_connected = false;
    bool calibrated = false;
    SensorHealth health = SensorHealth::INITIALIZING;

    bool drawer_open = false;
    bool reed_raw_high = true;
    uint32_t last_door_change_ms = 0;

    bool led_on = false;
    uint8_t led_brightness = 0;

    bool simulated = false;
};

}  // namespace dargy
