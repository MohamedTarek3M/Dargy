#pragma once

#include "../config/app_config.h"
#include "sensor_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dargy {

// Pure C++24-bit load cell processor:
// - Disconnect detection (DOUT ready timeout)
// - Saturated / floating ADC rail detection (0x7FFFFF / 0x800000 / -1 / 0)
// - Single-spike outlier rejection (while allowing genuine heavy step loads >= 3 samples)
// - Median-of-5 + EMA low-pass filtering
// - Rolling min/max stability window
// - Tare & known-weight calibration math
class WeightProcessor {
public:
    explicit WeightProcessor(const SensorConfig& cfg);

    void reset();
    void syncConfig(const SensorConfig& cfg);

    // Feed a poll cycle. If sample_ready is true, raw_reading is a fresh 24-bit signed HX711 reading.
    void update(uint64_t now_ms, bool sample_ready, int32_t raw_reading);

    bool tare(bool force, int32_t& out_tare_offset, std::string& err);
    bool calibrate(float known_weight_g, int32_t tare_offset, float& out_factor, std::string& err);
    void setDrawerState(bool open, bool raw_high, uint32_t last_change_ms);
    void setLightingState(bool on, uint8_t brightness);
    void setEmptyContainerWeight(float empty_g) { empty_container_g_ = empty_g; }

    const SensorSnapshot& snapshot() const { return snap_; }
    std::vector<WeightSample> history() const { return history_; }

private:
    SensorConfig cfg_;
    SensorSnapshot snap_;
    float empty_container_g_ = 0.0f;

    uint64_t last_ready_ms_ = 0;
    bool has_seen_sample_ = false;
    uint8_t consecutive_invalid_ = 0;
    uint8_t consecutive_outlier_ = 0;

    int32_t median_buf_[5] = {0, 0, 0, 0, 0};
    uint8_t median_count_ = 0;
    uint8_t median_idx_ = 0;

    bool ema_initialized_ = false;
    double ema_raw_ = 0.0;

    float stab_buf_[24] = {0.0f};
    uint8_t stab_count_ = 0;
    uint8_t stab_idx_ = 0;

    uint64_t last_hist_ms_ = 0;
    std::vector<WeightSample> history_;

    static bool isInvalidAdcCode(int32_t raw);
    int32_t computeMedian5() const;
    bool computeStability(float latest_g);
};

// Pure C++ software debouncer for MC-31 magnetic reed switch
class ReedDebouncer {
public:
    explicit ReedDebouncer(bool open_high = true, uint32_t debounce_ms = 40);

    void configure(bool open_high, uint32_t debounce_ms);
    void init(bool initial_pin_high, uint64_t now_ms);

    // Returns true if debounced drawer open/closed state changed on this tick
    bool update(bool raw_pin_high, uint64_t now_ms);

    bool isDrawerOpen() const { return open_high_ ? debounced_high_ : !debounced_high_; }
    bool debouncedPinHigh() const { return debounced_high_; }
    uint32_t lastChangeMs() const { return static_cast<uint32_t>(last_edge_ms_); }

private:
    bool open_high_ = true;
    uint32_t debounce_ms_ = 40;
    bool initialized_ = false;
    bool last_raw_high_ = true;
    bool debounced_high_ = true;
    uint64_t candidate_since_ms_ = 0;
    uint64_t last_edge_ms_ = 0;
};

}  // namespace dargy
