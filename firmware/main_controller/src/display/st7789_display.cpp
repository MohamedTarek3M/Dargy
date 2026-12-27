#include "st7789_display.h"

#include "../config/board_config.h"
#include "../utils/math_util.h"

#include <cmath>
#include <cstdio>

#ifdef ARDUINO
#include <Arduino.h>
#include <SPI.h>
#endif

namespace dargy {

bool DisplayModel::operator==(const DisplayModel& o) const {
    return device_name == o.device_name &&
           std::fabs(weight_g - o.weight_g) < 0.05f &&
           stable == o.stable &&
           sensor_connected == o.sensor_connected &&
           sensor_health == o.sensor_health &&
           estimated_qty == o.estimated_qty &&
           drawer_open == o.drawer_open &&
           led_on == o.led_on &&
           wifi_connected == o.wifi_connected &&
           ap_active == o.ap_active &&
           ip_address == o.ip_address &&
           camera_online == o.camera_online &&
           simulation_mode == o.simulation_mode &&
           alert_msg == o.alert_msg;
}

namespace {

// Landscape 320x172 inside ST7789 240x320 GRAM
constexpr uint16_t LAND_W = 320;
constexpr uint16_t LAND_H = 172;
constexpr uint16_t X_OFF  = 0;
constexpr uint16_t Y_OFF  = 34;

constexpr uint16_t COL_BG      = 0x0883; // Deep slate
constexpr uint16_t COL_CARD    = 0x18E5; // Card slate
constexpr uint16_t COL_BORDER  = 0x39E9;
constexpr uint16_t COL_TEXT    = 0xFFFF;
constexpr uint16_t COL_MUTED   = 0x9CF3;
constexpr uint16_t COL_ACCENT  = 0x3E7F; // Sky blue
constexpr uint16_t COL_OK      = 0x2629; // Green
constexpr uint16_t COL_WARN    = 0xFD20; // Amber
constexpr uint16_t COL_ERR     = 0xF8A2; // Red

// Minimal 5x7 ASCII glyph table (0x20..0x7E)
static const uint8_t FONT5X7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62}, {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14}, {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E}, {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40}, {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63}, {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04}, {0x40,0x40,0x40,0x40,0x40},
    {0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78}, {0x7F,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20},
    {0x38,0x44,0x44,0x48,0x7F}, {0x38,0x54,0x54,0x54,0x18}, {0x08,0x7E,0x09,0x01,0x02}, {0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7D,0x40,0x00}, {0x20,0x40,0x44,0x3D,0x00}, {0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00}, {0x7C,0x04,0x18,0x04,0x78}, {0x7C,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x14,0x14,0x14,0x08}, {0x08,0x14,0x14,0x18,0x7C}, {0x7C,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20}, {0x3C,0x40,0x40,0x20,0x7C}, {0x1C,0x20,0x40,0x20,0x1C}, {0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44}, {0x0C,0x50,0x50,0x50,0x3C}, {0x44,0x64,0x54,0x4C,0x44}, {0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x7F,0x00,0x00}, {0x00,0x41,0x36,0x08,0x00}, {0x10,0x08,0x08,0x10,0x08}
};

constexpr uint8_t LEDC_BLK_CH = 2;

}  // namespace

St7789Display::St7789Display(int8_t sck, int8_t mosi, int8_t cs, int8_t dc, int8_t rst, int8_t blk)
    : sck_(sck), mosi_(mosi), cs_(cs), dc_(dc), rst_(rst), blk_(blk) {}

bool St7789Display::begin() {
#ifdef ARDUINO
    if (dc_ < 0 || sck_ < 0 || mosi_ < 0) return false;
    pinMode(dc_, OUTPUT);
    if (cs_ >= 0) {
        pinMode(cs_, OUTPUT);
        digitalWrite(cs_, HIGH);
    }
    if (rst_ >= 0) {
        pinMode(rst_, OUTPUT);
        digitalWrite(rst_, HIGH);
        delay(10);
        digitalWrite(rst_, LOW);
        delay(20);
        digitalWrite(rst_, HIGH);
        delay(120);
    }
    if (blk_ >= 0) {
        ledcSetup(LEDC_BLK_CH, 5000, 8);
        ledcAttachPin(blk_, LEDC_BLK_CH);
        setBacklight(85);
    }

    SPI.begin(sck_, -1, mosi_, cs_);

    // ST7789V3 initialization sequence
    writeCommand(0x01);  // SWRESET
    delay(120);
    writeCommand(0x11);  // SLPOUT
    delay(120);
    writeCommand(0x3A);  // COLMOD: 16-bit RGB565
    writeData8(0x55);
    writeCommand(0x36);  // MADCTL: Landscape (MV | MX = 0x60)
    writeData8(0x60);
    writeCommand(0x21);  // INVON (required for IPS ST7789 panels)
    writeCommand(0x13);  // NORON
    writeCommand(0x29);  // DISPON
    delay(20);

    initialized_ = true;
    fillRect(0, 0, LAND_W, LAND_H, COL_BG);
    return true;
#else
    initialized_ = true;
    return true;
#endif
}

void St7789Display::setBacklight(uint8_t percent) {
#ifdef ARDUINO
    if (blk_ < 0) return;
    uint8_t p = clampVal<uint8_t>(percent, 0, 100);
    ledcWrite(LEDC_BLK_CH, static_cast<uint32_t>((p * 255U) / 100U));
#else
    (void)percent;
#endif
}

void St7789Display::renderIfChanged(const DisplayModel& model, uint64_t now_ms) {
    if (!initialized_) return;
    if (has_last_ && (now_ms - last_draw_ms_) < 250) return;
    if (has_last_ && model == last_model_) return;
    forceRedraw(model, now_ms);
}

void St7789Display::forceRedraw(const DisplayModel& model, uint64_t now_ms) {
    if (!initialized_) return;
    last_model_ = model;
    has_last_ = true;
    last_draw_ms_ = now_ms;
#ifdef ARDUINO
    drawFullScreen(model);
#endif
}

void St7789Display::writeCommand(uint8_t cmd) {
#ifdef ARDUINO
    uint8_t spi_mode = (cs_ >= 0) ? SPI_MODE0 : SPI_MODE3;
    SPI.beginTransaction(SPISettings(display_spec::SPI_HZ, MSBFIRST, spi_mode));
    digitalWrite(dc_, LOW);
    if (cs_ >= 0) digitalWrite(cs_, LOW);
    SPI.transfer(cmd);
    if (cs_ >= 0) digitalWrite(cs_, HIGH);
    SPI.endTransaction();
#else
    (void)cmd;
#endif
}

void St7789Display::writeData8(uint8_t v) {
    writeData(&v, 1);
}

void St7789Display::writeData(const uint8_t* data, size_t len) {
#ifdef ARDUINO
    if (!data || len == 0) return;
    uint8_t spi_mode = (cs_ >= 0) ? SPI_MODE0 : SPI_MODE3;
    SPI.beginTransaction(SPISettings(display_spec::SPI_HZ, MSBFIRST, spi_mode));
    digitalWrite(dc_, HIGH);
    if (cs_ >= 0) digitalWrite(cs_, LOW);
    SPI.writeBytes(data, len);
    if (cs_ >= 0) digitalWrite(cs_, HIGH);
    SPI.endTransaction();
#else
    (void)data;
    (void)len;
#endif
}

void St7789Display::setAddrWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    uint16_t ax0 = x0 + X_OFF, ax1 = x1 + X_OFF;
    uint16_t ay0 = y0 + Y_OFF, ay1 = y1 + Y_OFF;
    uint8_t caset[4] = {
        static_cast<uint8_t>(ax0 >> 8), static_cast<uint8_t>(ax0 & 0xFF),
        static_cast<uint8_t>(ax1 >> 8), static_cast<uint8_t>(ax1 & 0xFF)
    };
    uint8_t raset[4] = {
        static_cast<uint8_t>(ay0 >> 8), static_cast<uint8_t>(ay0 & 0xFF),
        static_cast<uint8_t>(ay1 >> 8), static_cast<uint8_t>(ay1 & 0xFF)
    };
    writeCommand(0x2A);
    writeData(caset, 4);
    writeCommand(0x2B);
    writeData(raset, 4);
    writeCommand(0x2C);
}

void St7789Display::fillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color565) {
#ifdef ARDUINO
    if (x >= LAND_W || y >= LAND_H || w == 0 || h == 0) return;
    if (x + w > LAND_W) w = LAND_W - x;
    if (y + h > LAND_H) h = LAND_H - y;
    setAddrWindow(x, y, x + w - 1, y + h - 1);

    // Stream using a small stack buffer (zero large heap allocs)
    uint8_t row_buf[640];  // 320 * 2 bytes max
    uint8_t hi = static_cast<uint8_t>(color565 >> 8);
    uint8_t lo = static_cast<uint8_t>(color565 & 0xFF);
    for (uint16_t i = 0; i < w; ++i) {
        row_buf[i * 2] = hi;
        row_buf[i * 2 + 1] = lo;
    }

    uint8_t spi_mode = (cs_ >= 0) ? SPI_MODE0 : SPI_MODE3;
    SPI.beginTransaction(SPISettings(display_spec::SPI_HZ, MSBFIRST, spi_mode));
    digitalWrite(dc_, HIGH);
    if (cs_ >= 0) digitalWrite(cs_, LOW);
    for (uint16_t r = 0; r < h; ++r) {
        SPI.writeBytes(row_buf, w * 2);
    }
    if (cs_ >= 0) digitalWrite(cs_, HIGH);
    SPI.endTransaction();
#else
    (void)x; (void)y; (void)w; (void)h; (void)color565;
#endif
}

void St7789Display::drawChar(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale) {
    if (c < 0x20 || c > 0x7E) c = '?';
    const uint8_t* glyph = FONT5X7[c - 0x20];
    uint16_t cw = 6 * scale;
    uint16_t ch = 7 * scale;
    if (x + cw > LAND_W || y + ch > LAND_H) return;

#ifdef ARDUINO
    uint8_t buf[18 * 21 * 2];  // supports up to scale=3 (18x21 = 756 bytes)
    if (scale > 3) scale = 3;
    size_t idx = 0;
    uint8_t fhi = static_cast<uint8_t>(fg >> 8), flo = static_cast<uint8_t>(fg & 0xFF);
    uint8_t bhi = static_cast<uint8_t>(bg >> 8), blo = static_cast<uint8_t>(bg & 0xFF);

    for (uint8_t row = 0; row < 7; ++row) {
        for (uint8_t sy = 0; sy < scale; ++sy) {
            for (uint8_t col = 0; col < 6; ++col) {
                bool on = (col < 5) && ((glyph[col] >> row) & 0x01);
                for (uint8_t sx = 0; sx < scale; ++sx) {
                    buf[idx++] = on ? fhi : bhi;
                    buf[idx++] = on ? flo : blo;
                }
            }
        }
    }
    setAddrWindow(x, y, x + cw - 1, y + ch - 1);
    writeData(buf, idx);
#else
    (void)glyph; (void)fg; (void)bg;
#endif
}

void St7789Display::drawText(uint16_t x, uint16_t y, const std::string& text, uint16_t fg, uint16_t bg, uint8_t scale) {
    uint16_t cursor = x;
    uint16_t step = 6 * scale;
    for (char c : text) {
        if (cursor + step > LAND_W) break;
        drawChar(cursor, y, c, fg, bg, scale);
        cursor += step;
    }
}

void St7789Display::drawFullScreen(const DisplayModel& m) {
    fillRect(0, 0, LAND_W, LAND_H, COL_BG);

    // Header bar
    uint16_t hdr_col = m.simulation_mode ? COL_WARN : COL_CARD;
    uint16_t hdr_txt = m.simulation_mode ? 0x0000 : COL_TEXT;
    fillRect(0, 0, LAND_W, 28, hdr_col);
    std::string title = m.simulation_mode ? ("[SIM] " + m.device_name) : m.device_name;
    drawText(8, 7, title, hdr_txt, hdr_col, 2);

    // Weight card (left)
    fillRect(8, 36, 196, 72, COL_CARD);
    drawText(16, 44, "WEIGHT", COL_MUTED, COL_CARD, 1);
    char wbuf[24];
    if (!m.sensor_connected) {
        std::snprintf(wbuf, sizeof(wbuf), m.sensor_health == SensorHealth::INVALID_READING ? "BAD ADC" : "NO CELL");
        drawText(16, 60, wbuf, COL_ERR, COL_CARD, 3);
    } else {
        std::snprintf(wbuf, sizeof(wbuf), "%.1f g", m.weight_g);
        drawText(16, 60, wbuf, m.stable ? COL_OK : COL_TEXT, COL_CARD, 3);
    }
    drawText(16, 92, m.stable ? "STABLE" : (m.sensor_connected ? "SETTLING..." : "CHECK WIRING"),
             m.stable ? COL_OK : COL_WARN, COL_CARD, 1);

    // Quantity & Door card (right)
    fillRect(212, 36, 100, 72, COL_CARD);
    drawText(220, 44, "EST QTY", COL_MUTED, COL_CARD, 1);
    char qbuf[16];
    if (m.estimated_qty >= 0) std::snprintf(qbuf, sizeof(qbuf), "%ld", static_cast<long>(m.estimated_qty));
    else std::snprintf(qbuf, sizeof(qbuf), "--");
    drawText(220, 58, qbuf, COL_ACCENT, COL_CARD, 2);
    drawText(220, 82, m.drawer_open ? "DOOR: OPEN" : "DOOR: SHUT",
             m.drawer_open ? COL_WARN : COL_OK, COL_CARD, 1);
    drawText(220, 94, m.led_on ? "LED: ON" : "LED: OFF",
             m.led_on ? COL_ACCENT : COL_MUTED, COL_CARD, 1);

    // Connectivity row
    fillRect(8, 114, 304, 26, COL_CARD);
    std::string net_str = m.wifi_connected ? ("WIFI " + m.ip_address)
                                           : (m.ap_active ? ("AP " + m.ip_address) : "NET OFFLINE");
    drawText(16, 123, net_str, (m.wifi_connected || m.ap_active) ? COL_OK : COL_ERR, COL_CARD, 1);
    drawText(234, 123, m.camera_online ? "CAM: OK" : "CAM: OFF",
             m.camera_online ? COL_OK : COL_WARN, COL_CARD, 1);

    // Alert / Footer bar
    bool has_alert = !m.alert_msg.empty();
    fillRect(8, 145, 304, 21, has_alert ? COL_ERR : COL_CARD);
    drawText(16, 152, has_alert ? m.alert_msg : "DARGY LOCAL SYSTEM READY",
             has_alert ? COL_TEXT : COL_MUTED, has_alert ? COL_ERR : COL_CARD, 1);
}

}  // namespace dargy
