#include "hx711_driver.h"

#ifdef ARDUINO

#include <Arduino.h>

namespace dargy {

namespace {
portMUX_TYPE g_hx_mux = portMUX_INITIALIZER_UNLOCKED;
}

Hx711Driver::Hx711Driver(int8_t dout_pin, int8_t sck_pin)
    : dout_pin_(dout_pin), sck_pin_(sck_pin) {}

void Hx711Driver::begin() {
    pinMode(dout_pin_, INPUT);
    pinMode(sck_pin_, OUTPUT);
    digitalWrite(sck_pin_, LOW);
}

bool Hx711Driver::isReady() const {
    return digitalRead(dout_pin_) == LOW;
}

bool Hx711Driver::readRaw24(int32_t& out_raw) {
    if (!isReady()) return false;

    uint32_t raw = 0;
    // Critical section strictly protects the ~30 us 25-clock burst so RTOS interrupts
    // do not stretch SCK HIGH past 60 us (which would inadvertently power down HX711).
    portENTER_CRITICAL(&g_hx_mux);
    for (uint8_t i = 0; i < 24; ++i) {
        digitalWrite(sck_pin_, HIGH);
        delayMicroseconds(1);
        raw = (raw << 1) | (digitalRead(dout_pin_) ? 1U : 0U);
        digitalWrite(sck_pin_, LOW);
        delayMicroseconds(1);
    }
    // 25th pulse selects Channel A, Gain = 128
    digitalWrite(sck_pin_, HIGH);
    delayMicroseconds(1);
    digitalWrite(sck_pin_, LOW);
    delayMicroseconds(1);
    portEXIT_CRITICAL(&g_hx_mux);

    // Sign-extend 24-bit two's complement to 32-bit int
    if (raw & 0x00800000UL) {
        raw |= 0xFF000000UL;
    }
    out_raw = static_cast<int32_t>(raw);
    return true;
}

void Hx711Driver::powerDown() {
    digitalWrite(sck_pin_, LOW);
    digitalWrite(sck_pin_, HIGH);
}

void Hx711Driver::wakeUp() {
    digitalWrite(sck_pin_, LOW);
}

}  // namespace dargy

#endif
