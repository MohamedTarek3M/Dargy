#include "weight_processor.h"
#include "../utils/math_util.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace dargy {

WeightProcessor::WeightProcessor(const SensorConfig& cfg) : cfg_(cfg) {
    reset();
}

void WeightProcessor::reset() {
    last_ready_ms_ = 0;
    has_seen_sample_ = false;
    consecutive_invalid_ = 0;
    consecutive_outlier_ = 0;
    median_count_ = 0;
    median_idx_ = 0;
    ema_initialized_ = false;
    ema_raw_ = 0.0;
    stab_count_ = 0;
    stab_idx_ = 0;
    last_hist_ms_ = 0;
    history_.clear();

    snap_ = SensorSnapshot{};
    snap_.calibrated = cfg_.calibrated;
    snap_.health = SensorHealth::INITIALIZING;
    snap_.simulated = false;
}

void WeightProcessor::syncConfig(const SensorConfig& cfg) {
    cfg_ = cfg;
    snap_.calibrated = cfg_.calibrated;
}

bool WeightProcessor::isInvalidAdcCode(int32_t raw) {
    // 24-bit signed HX711 full-scale rail codes and shorted-zero/stuck-high (-1) faults
    return raw == 8388607 || raw == -8388608 || raw == -1 || raw == 0;
}

int32_t WeightProcessor::computeMedian5() const {
    uint8_t n = median_count_;
    std::array<int32_t, 5> tmp{};
    for (uint8_t i = 0; i < n; ++i) {
        tmp[i] = median_buf_[i];
    }
    std::sort(tmp.begin(), tmp.begin() + n);
    return tmp[n / 2];
}

bool WeightProcessor::computeStability(float latest_g) {
    uint8_t target_n = clampVal<uint8_t>(cfg_.stability_samples, 3, 24);
    stab_buf_[stab_idx_] = latest_g;
    stab_idx_ = (stab_idx_ + 1) % target_n;
    if (stab_count_ < target_n) {
        ++stab_count_;
    }
    if (stab_count_ < target_n) {
        return false;
    }
    float mn = stab_buf_[0];
    float mx = stab_buf_[0];
    for (uint8_t i = 1; i < target_n; ++i) {
        if (stab_buf_[i] < mn) mn = stab_buf_[i];
        if (stab_buf_[i] > mx) mx = stab_buf_[i];
    }
    return (mx - mn) <= cfg_.stability_band_g;
}

void WeightProcessor::update(uint64_t now_ms, bool sample_ready, int32_t raw_reading) {
    snap_.ts_ms = now_ms;
    snap_.calibrated = cfg_.calibrated;
    snap_.simulated = false;

    if (!sample_ready) {
        if (has_seen_sample_ && (now_ms - last_ready_ms_) > cfg_.disconnect_timeout_ms) {
            snap_.sensor_connected = false;
            snap_.stable = false;
            snap_.health = SensorHealth::DISCONNECTED;
        } else if (!has_seen_sample_ && now_ms > cfg_.disconnect_timeout_ms) {
            snap_.sensor_connected = false;
            snap_.stable = false;
            snap_.health = SensorHealth::DISCONNECTED;
        }
        return;
    }

    has_seen_sample_ = true;
    last_ready_ms_ = now_ms;
    snap_.raw_reading = raw_reading;

    if (isInvalidAdcCode(raw_reading)) {
        if (consecutive_invalid_ < 10) ++consecutive_invalid_;
        if (consecutive_invalid_ >= 3) {
            snap_.sensor_connected = false;
            snap_.stable = false;
            snap_.health = SensorHealth::INVALID_READING;
        }
        return;
    }
    consecutive_invalid_ = 0;

    float cal = (cfg_.calibration_factor > 0.001f) ? cfg_.calibration_factor : 420.0f;

    // Single-spike outlier protection: reject isolated huge glitches while permitting real step loads (>= 3 samples).
    if (ema_initialized_) {
        float prev_g = static_cast<float>((ema_raw_ - cfg_.tare_offset) / cal);
        float cand_g = static_cast<float>((static_cast<double>(raw_reading) - cfg_.tare_offset) / cal);
        if (std::fabs(cand_g - prev_g) > cfg_.outlier_jump_g) {
            if (consecutive_outlier_ < 2) {
                ++consecutive_outlier_;
                return;
            }
            // Sustained step load confirmed across 3 samples: reset filter window cleanly
            median_count_ = 0;
            median_idx_ = 0;
            ema_initialized_ = false;
            stab_count_ = 0;
            stab_idx_ = 0;
        }
    }
    consecutive_outlier_ = 0;

    median_buf_[median_idx_] = raw_reading;
    median_idx_ = (median_idx_ + 1) % 5;
    if (median_count_ < 5) ++median_count_;

    int32_t med = computeMedian5();
    if (!ema_initialized_) {
        ema_raw_ = static_cast<double>(med);
        ema_initialized_ = true;
    } else {
        double alpha = clampVal<double>(cfg_.ema_alpha, 0.05, 1.0);
        ema_raw_ = alpha * static_cast<double>(med) + (1.0 - alpha) * ema_raw_;
    }

    snap_.sensor_connected = true;
    snap_.health = SensorHealth::OK;
    snap_.filtered_raw = static_cast<int32_t>(std::llround(ema_raw_));

    float raw_g = static_cast<float>((ema_raw_ - static_cast<double>(cfg_.tare_offset)) / cal);
    if (std::fabs(raw_g) < (cfg_.deadband_g * 0.25f)) {
        raw_g = 0.0f;
    }
    snap_.weight_g = std::round(raw_g * 100.0f) / 100.0f;
    snap_.tare_weight_g = empty_container_g_;
    snap_.net_weight_g = std::round((snap_.weight_g - empty_container_g_) * 100.0f) / 100.0f;
    snap_.stable = computeStability(snap_.weight_g);

    if (now_ms - last_hist_ms_ >= 500 || history_.empty()) {
        last_hist_ms_ = now_ms;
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
}

bool WeightProcessor::tare(bool force, int32_t& out_tare_offset, std::string& err) {
    if (!snap_.sensor_connected && !force) {
        err = "Load cell disconnected or invalid";
        return false;
    }
    if (!ema_initialized_) {
        if (!force) {
            err = "No valid load cell samples available yet";
            return false;
        }
        out_tare_offset = 0;
    } else {
        out_tare_offset = static_cast<int32_t>(std::llround(ema_raw_));
    }
    cfg_.tare_offset = out_tare_offset;
    stab_count_ = 0;
    stab_idx_ = 0;
    snap_.weight_g = 0.0f;
    snap_.net_weight_g = -empty_container_g_;
    snap_.stable = false;
    return true;
}

bool WeightProcessor::calibrate(float known_weight_g, int32_t tare_offset, float& out_factor, std::string& err) {
    if (!snap_.sensor_connected) {
        err = "Load cell is disconnected";
        return false;
    }
    if (known_weight_g < 1.0f || known_weight_g > 5000.0f) {
        err = "Calibration reference weight must be between 1g and 5000g";
        return false;
    }
    if (!ema_initialized_) {
        err = "No valid samples available for calibration";
        return false;
    }
    double delta = ema_raw_ - static_cast<double>(tare_offset);
    if (std::fabs(delta) < 50.0) {
        err = "Measured weight change too small; place calibration mass on tray first";
        return false;
    }
    out_factor = static_cast<float>(std::fabs(delta) / static_cast<double>(known_weight_g));
    cfg_.calibration_factor = out_factor;
    cfg_.tare_offset = tare_offset;
    cfg_.calibrated = true;
    snap_.calibrated = true;
    stab_count_ = 0;
    stab_idx_ = 0;
    return true;
}

void WeightProcessor::setDrawerState(bool open, bool raw_high, uint32_t last_change_ms) {
    snap_.drawer_open = open;
    snap_.reed_raw_high = raw_high;
    snap_.last_door_change_ms = last_change_ms;
}

void WeightProcessor::setLightingState(bool on, uint8_t brightness) {
    snap_.led_on = on && brightness > 0;
    snap_.led_brightness = on ? brightness : 0;
}

ReedDebouncer::ReedDebouncer(bool open_high, uint32_t debounce_ms)
    : open_high_(open_high), debounce_ms_(debounce_ms) {}

void ReedDebouncer::configure(bool open_high, uint32_t debounce_ms) {
    open_high_ = open_high;
    debounce_ms_ = debounce_ms;
}

void ReedDebouncer::init(bool initial_pin_high, uint64_t now_ms) {
    initialized_ = true;
    last_raw_high_ = initial_pin_high;
    debounced_high_ = initial_pin_high;
    candidate_since_ms_ = now_ms;
    last_edge_ms_ = now_ms;
}

bool ReedDebouncer::update(bool raw_pin_high, uint64_t now_ms) {
    if (!initialized_) {
        init(raw_pin_high, now_ms);
        return false;
    }
    if (raw_pin_high != last_raw_high_) {
        last_raw_high_ = raw_pin_high;
        candidate_since_ms_ = now_ms;
    }
    if (raw_pin_high != debounced_high_ && (now_ms - candidate_since_ms_) >= debounce_ms_) {
        debounced_high_ = raw_pin_high;
        last_edge_ms_ = now_ms;
        return true;
    }
    return false;
}

}  // namespace dargy
