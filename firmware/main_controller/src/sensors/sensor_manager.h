#pragma once

#include "../config/config_manager.h"
#include "hx711_driver.h"
#include "sensor_types.h"
#include "weight_processor.h"

#include <cstdint>
#include <string>
#include <vector>

#ifdef ARDUINO
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

namespace dargy {

struct DoorTransition {
    bool changed = false;
    bool now_open = false;
};

// Coordinates non-blocking HX711 + MC-31 reed acquisition in a dedicated FreeRTOS task (Core 0)
// and publishes thread-safe snapshots for HTTP, WebSocket, TFT, and Inventory logic.
class SensorManager {
public:
    SensorManager(ConfigManager& cfg, int8_t hx_dout, int8_t hx_sck, int8_t reed_pin);

    void begin();
    void syncConfig();

    SensorSnapshot getSnapshot() const;
    std::vector<WeightSample> getHistory() const;
    DoorTransition consumeDoorTransition();
    void setLightingState(bool on, uint8_t brightness);
    void setEmptyContainerWeight(float empty_g);

    bool tare(bool force, int32_t& out_tare_offset, std::string& err);
    bool calibrate(float known_weight_g, float& out_factor, std::string& err);

private:
    ConfigManager& cfg_;
    int8_t reed_pin_;
    WeightProcessor processor_;
    ReedDebouncer debouncer_;

    bool pending_door_transition_ = false;
    bool pending_door_open_ = false;

#ifdef ARDUINO
    Hx711Driver hx_;
    mutable portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
    TaskHandle_t task_handle_ = nullptr;
    static void taskEntry(void* arg);
    void taskLoop();
#endif
};

}  // namespace dargy
