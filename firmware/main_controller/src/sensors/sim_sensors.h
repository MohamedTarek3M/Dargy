#pragma once

#include "../config/config_manager.h"
#include "../sensors/sensor_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dargy {

// Isolated simulated sensor backend.
// Only used when DARGY_ALLOW_SIMULATION == 1 and sensor.simulation_mode == true.
class SimSensorController {
public:
    explicit SimSensorController(const ConfigManager& cfg);

    void tick(uint64_t now_ms);
    bool applySimStateJson(const std::string& body, std::string& err);

    bool tare(bool force, int32_t& out_tare_offset, std::string& err);
    bool calibrate(float known_weight_g, float& out_factor, int32_t tare_offset, std::string& err);
    void setLighting(bool on, uint8_t brightness);

    SensorSnapshot snapshot() const { return snap_; }
    std::vector<WeightSample> history() const { return history_; }

private:
    const ConfigManager& cfg_;
    SensorSnapshot snap_;
    std::vector<WeightSample> history_;
    float target_weight_g_ = 0.0f;
    bool inject_disconnect_ = false;
    bool inject_unstable_ = false;
    uint64_t last_sample_ms_ = 0;
};

}  // namespace dargy
