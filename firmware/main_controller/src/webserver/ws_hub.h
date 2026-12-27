#pragma once

#include <cstdint>
#include <functional>
#include <string>

#ifdef ARDUINO

#include <WiFi.h>

namespace dargy {

class WsHub {
public:
    static constexpr size_t MAX_CLIENTS = 4;

    explicit WsHub(uint16_t port = 81);

    void begin();
    void loop();
    void broadcastText(const std::string& text);
    uint32_t clientCount() const;

    void setOnConnectSnapshot(std::function<std::string()> fn) {
        on_connect_snapshot_ = std::move(fn);
    }

private:
    struct Slot {
        WiFiClient client;
        bool active = false;
        bool handshake_done = false;
        uint32_t connected_ms = 0;
        std::string rx_buf;
    };

    WiFiServer server_;
    Slot slots_[MAX_CLIENTS];
    std::function<std::string()> on_connect_snapshot_;

    void acceptNewClients();
    void serviceSlot(Slot& s);
    bool processHandshake(Slot& s);
    void drainFrames(Slot& s);
    bool sendFrame(WiFiClient& c, uint8_t opcode, const uint8_t* payload, size_t len);
};

}  // namespace dargy

#endif
