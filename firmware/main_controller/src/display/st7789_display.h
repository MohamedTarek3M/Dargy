#pragma once

#include "../sensors/sensor_types.h"

#include <cstdint>
#include <string>

namespace dargy {

struct DisplayModel {
    std::string device_name = "Dargy";
    float weight_g = 0.0f;
    bool stable = false;
    bool sensor_connected = false;
    SensorHealth sensor_health = SensorHealth::INITIALIZING;
    int32_t estimated_qty = -1;  // -1 = unavailable / unverified
    bool drawer_open = false;
    bool led_on = false;
    bool wifi_connected = false;
    bool ap_active = false;
    std::string ip_address = "0.0.0.0";
    bool camera_online = false;
    bool simulation_mode = false;
    std::string alert_msg;

    bool operator==(const DisplayModel& o) const;
    bool operator!=(const DisplayModel& o) const { return !(*this == o); }
};

class St7789Display {
public:
    St7789Display(int8_t sck, int8_t mosi, int8_t cs, int8_t dc, int8_t rst, int8_t blk);

    bool begin();
    void setBacklight(uint8_t percent);
    void renderIfChanged(const DisplayModel& model, uint64_t now_ms);
    void forceRedraw(const DisplayModel& model, uint64_t now_ms);

private:
    int8_t sck_;
    int8_t mosi_;
    int8_t cs_;
    int8_t dc_;
    int8_t rst_;
    int8_t blk_;

    bool initialized_ = false;
    bool has_last_ = false;
    DisplayModel last_model_;
    uint64_t last_draw_ms_ = 0;

    void writeCommand(uint8_t cmd);
    void writeData(const uint8_t* data, size_t len);
    void writeData8(uint8_t v);
    void setAddrWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);
    void fillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color565);
    void drawChar(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale);
    void drawText(uint16_t x, uint16_t y, const std::string& text, uint16_t fg, uint16_t bg, uint8_t scale);
    void drawFullScreen(const DisplayModel& m);
};

}  // namespace dargy
