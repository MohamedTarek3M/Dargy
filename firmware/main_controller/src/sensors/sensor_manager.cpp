#include "sensor_manager.h"

#ifdef ARDUINO

#include <Arduino.h>

namespace dargy {

SensorManager::SensorManager(ConfigManager& cfg, int8_t hx_dout, int8_t hx_sck, int8_t reed_pin)
    : cfg_(cfg),
      reed_pin_(reed_pin),
      processor_(cfg.config().sensor),
      debouncer_(cfg.config().sensor.reed_open_high, cfg.config().sensor.reed_debounce_ms),
      hx_(hx_dout, hx_sck) {}

void SensorManager::begin() {
    hx_.begin();
    pinMode(reed_pin_, INPUT_PULLUP);
    bool initial_pin_high = (digitalRead(reed_pin_) == HIGH);
    uint64_t now = millis();
    debouncer_.configure(cfg_.config().sensor.reed_open_high, cfg_.config().sensor.reed_debounce_ms);
    debouncer_.init(initial_pin_high, now);
    processor_.setDrawerState(debouncer_.isDrawerOpen(), initial_pin_high, static_cast<uint32_t>(now));

    // Pin sensor acquisition to Core 0 so Wi-Fi/WebServer on Core 1 cannot stall HX711 polling.
    xTaskCreatePinnedToCore(taskEntry, "DargySensors", 4096, this, 2, &task_handle_, 0);
}

void SensorManager::syncConfig() {
    portENTER_CRITICAL(&lock_);
    processor_.syncConfig(cfg_.config().sensor);
    debouncer_.configure(cfg_.config().sensor.reed_open_high, cfg_.config().sensor.reed_debounce_ms);
    portEXIT_CRITICAL(&lock_);
}

void SensorManager::taskEntry(void* arg) {
    static_cast<SensorManager*>(arg)->taskLoop();
}

void SensorManager::taskLoop() {
    for (;;) {
        uint64_t now = millis();
        bool raw_pin_high = (digitalRead(reed_pin_) == HIGH);

        int32_t raw_adc = 0;
        bool sample_ready = hx_.isReady();
        if (sample_ready) {
            sample_ready = hx_.readRaw24(raw_adc);
        }

        portENTER_CRITICAL(&lock_);
        processor_.update(now, sample_ready, raw_adc);
        if (debouncer_.update(raw_pin_high, now)) {
            pending_door_transition_ = true;
            pending_door_open_ = debouncer_.isDrawerOpen();
        }
        processor_.setDrawerState(debouncer_.isDrawerOpen(), raw_pin_high, debouncer_.lastChangeMs());
        portEXIT_CRITICAL(&lock_);

        vTaskDelay(pdMS_TO_TICKS(15));
    }
}

SensorSnapshot SensorManager::getSnapshot() const {
    portENTER_CRITICAL(&lock_);
    SensorSnapshot copy = processor_.snapshot();
    portEXIT_CRITICAL(&lock_);
    return copy;
}

std::vector<WeightSample> SensorManager::getHistory() const {
    portENTER_CRITICAL(&lock_);
    std::vector<WeightSample> copy = processor_.history();
    portEXIT_CRITICAL(&lock_);
    return copy;
}

DoorTransition SensorManager::consumeDoorTransition() {
    DoorTransition t;
    portENTER_CRITICAL(&lock_);
    if (pending_door_transition_) {
        t.changed = true;
        t.now_open = pending_door_open_;
        pending_door_transition_ = false;
    }
    portEXIT_CRITICAL(&lock_);
    return t;
}

void SensorManager::setLightingState(bool on, uint8_t brightness) {
    portENTER_CRITICAL(&lock_);
    processor_.setLightingState(on, brightness);
    portEXIT_CRITICAL(&lock_);
}

void SensorManager::setEmptyContainerWeight(float empty_g) {
    portENTER_CRITICAL(&lock_);
    processor_.setEmptyContainerWeight(empty_g);
    portEXIT_CRITICAL(&lock_);
}

bool SensorManager::tare(bool force, int32_t& out_tare_offset, std::string& err) {
    portENTER_CRITICAL(&lock_);
    bool ok = processor_.tare(force, out_tare_offset, err);
    portEXIT_CRITICAL(&lock_);
    return ok;
}

bool SensorManager::calibrate(float known_weight_g, float& out_factor, std::string& err) {
    portENTER_CRITICAL(&lock_);
    bool ok = processor_.calibrate(known_weight_g, cfg_.config().sensor.tare_offset, out_factor, err);
    portEXIT_CRITICAL(&lock_);
    return ok;
}

}  // namespace dargy

#endif
