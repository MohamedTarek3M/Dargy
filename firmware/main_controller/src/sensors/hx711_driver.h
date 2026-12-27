#pragma once

#include <cstdint>

namespace dargy {

#ifdef ARDUINO

// Non-blocking HX711 24-bit ADC driver (Gain 128 on Channel A = 25 clock pulses).
// Never blocks waiting for DOUT LOW; caller polls isReady() and reads in ~30 us.
class Hx711Driver {
public:
    Hx711Driver(int8_t dout_pin, int8_t sck_pin);

    void begin();
    bool isReady() const;
    bool readRaw24(int32_t& out_raw);
    void powerDown();
    void wakeUp();

private:
    int8_t dout_pin_;
    int8_t sck_pin_;
};

#endif

}  // namespace dargy
