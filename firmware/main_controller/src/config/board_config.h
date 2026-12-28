#pragma once

#include <stdint.h>

namespace dargy {

// =============================================================================
// Dargy Main Controller — Hardware & Pin Configuration
// Target: ESP32 Development Board (CH340 USB-C, ESP32-WROOM-32, 4MB Flash)
// =============================================================================

constexpr const char* FIRMWARE_VERSION = "0.2.0";
constexpr const char* DEFAULT_DRAWER_ID = "drawer-1";
constexpr const char* DEFAULT_DRAWER_NAME = "Main Storage Drawer";

// Hardware simulation guard: set to 1 to force simulation at compile time,
// or toggle runtime simulation cleanly via SimConfig only when enabled.
#ifndef DARGY_ALLOW_SIMULATION
#define DARGY_ALLOW_SIMULATION 1
#endif

// Battery monitoring hardware is NOT present in the baseline BOM.
// Never report battery voltage/percentage unless a resistor divider or INA219
// is physically wired and explicitly enabled here.
#ifndef DARGY_HAS_BATTERY_MONITOR
#define DARGY_HAS_BATTERY_MONITOR 0
#endif

// ST7789 1.47-inch 8-pin SPI TFT (172x320 native, portrait offsets 34,0)
namespace pins {
constexpr int8_t TFT_SCK  = 18;
constexpr int8_t TFT_MOSI = 23;
constexpr int8_t TFT_CS   = 5;   // Set to -1 if using a CS-less TFT breakout
constexpr int8_t TFT_DC   = 26;
constexpr int8_t TFT_RST  = 25;
constexpr int8_t TFT_BLK  = 27;  // PWM backlight control

// HX711 24-bit Load Cell Amplifier (5kg Straight Bar Load Cell)
// Ensure DOUT logic does not exceed 3.3V!
constexpr int8_t HX711_DOUT = 34; // Input-only GPIO (safe, no boot pull conflict)
constexpr int8_t HX711_SCK  = 32; // Bidirectional GPIO output

// MC-38 Magnetic Reed Switch (NC: magnet near/closed=LOW, magnet away/open=HIGH with pullup)
constexpr int8_t REED_DOOR  = 16; // Internal INPUT_PULLUP + optional external 10k pullup

// 2x IRLZ44Z N-Channel MOSFETs driving 2x6 White 5mm Straw Hat LEDs (100R each on 5V)
// Hardware: 220R gate resistor + 10k gate-to-GND pulldown on each channel
constexpr int8_t LED_MOSFET_1 = 13;
constexpr int8_t LED_MOSFET_2 = 4;

// Reserved Expansion Pins (unassigned in 1-drawer baseline)
constexpr int8_t RESERVED_I2C_SDA = 21;
constexpr int8_t RESERVED_I2C_SCL = 22;
constexpr int8_t RESERVED_VBAT_ADC = 35; // ADC1_CH7 (unused until divider wired)
constexpr int8_t RESERVED_BUS_RX  = 33;  // Reassigned from REED_DOOR (UART2 / future TWAI(CAN))
constexpr int8_t RESERVED_BUS_TX  = 17;  // UART2 / future TWAI(CAN)
}  // namespace pins

namespace display_spec {
constexpr uint16_t WIDTH    = 172;
constexpr uint16_t HEIGHT   = 320;
constexpr uint16_t X_OFFSET = 34;
constexpr uint16_t Y_OFFSET = 0;
constexpr uint32_t SPI_HZ   = 27000000UL;
}  // namespace display_spec

namespace storage_limits {
constexpr uint8_t  MAX_CAPTURES      = 5;
constexpr uint32_t MAX_CAPTURE_BYTES = 122880; // 120 KB JPEG upper bound
constexpr uint32_t MAX_REF_BYTES     = 25600;  // 25 KB reference thumbnail bound
constexpr uint16_t MAX_EVENTS        = 200;
constexpr uint16_t MAX_ITEMS         = 64;
constexpr uint16_t MAX_RECOGNITIONS  = 20;
constexpr uint32_t MAX_JSON_BODY     = 8192;
}  // namespace storage_limits

}  // namespace dargy
