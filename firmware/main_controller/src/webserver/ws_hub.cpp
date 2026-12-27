#include "ws_hub.h"

#ifdef ARDUINO

#include "../utils/crypto_util.h"

#include <cctype>
#include <cstring>

namespace dargy {

namespace {
std::string trimWs(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}
}  // namespace

WsHub::WsHub(uint16_t port) : server_(port) {}

void WsHub::begin() {
    server_.begin();
    server_.setNoDelay(true);
}

void WsHub::loop() {
    acceptNewClients();
    for (auto& s : slots_) {
        if (s.active) serviceSlot(s);
    }
}

void WsHub::acceptNewClients() {
    WiFiClient incoming = server_.available();
    if (!incoming) return;

    int target = -1;
    uint32_t oldest_ms = UINT32_MAX;
    int oldest_idx = 0;
    for (size_t i = 0; i < MAX_CLIENTS; ++i) {
        if (!slots_[i].active || !slots_[i].client.connected()) {
            slots_[i].active = false;
            target = static_cast<int>(i);
            break;
        }
        if (slots_[i].connected_ms < oldest_ms) {
            oldest_ms = slots_[i].connected_ms;
            oldest_idx = static_cast<int>(i);
        }
    }
    if (target < 0) {
        slots_[oldest_idx].client.stop();
        target = oldest_idx;
    }

    slots_[target].client = incoming;
    slots_[target].client.setNoDelay(true);
    slots_[target].active = true;
    slots_[target].handshake_done = false;
    slots_[target].connected_ms = millis();
    slots_[target].rx_buf.clear();
}

void WsHub::serviceSlot(Slot& s) {
    if (!s.client.connected()) {
        s.client.stop();
        s.active = false;
        s.rx_buf.clear();
        return;
    }

    if (!s.handshake_done) {
        if (millis() - s.connected_ms > 3000) {
            s.client.stop();
            s.active = false;
            return;
        }
        if (!processHandshake(s)) return;
        if (on_connect_snapshot_) {
            std::string snap = on_connect_snapshot_();
            if (!snap.empty()) {
                sendFrame(s.client, 0x01, reinterpret_cast<const uint8_t*>(snap.data()), snap.size());
            }
        }
        return;
    }

    drainFrames(s);
}

bool WsHub::processHandshake(Slot& s) {
    while (s.client.available() > 0 && s.rx_buf.size() < 2048) {
        s.rx_buf.push_back(static_cast<char>(s.client.read()));
        if (s.rx_buf.size() >= 4 &&
            s.rx_buf.compare(s.rx_buf.size() - 4, 4, "\r\n\r\n") == 0) {
            break;
        }
    }
    size_t hdr_end = s.rx_buf.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        if (s.rx_buf.size() >= 2048) {
            s.client.stop();
            s.active = false;
        }
        return false;
    }

    std::string ws_key;
    size_t pos = 0;
    while (pos < hdr_end) {
        size_t eol = s.rx_buf.find("\r\n", pos);
        if (eol == std::string::npos) break;
        std::string line = s.rx_buf.substr(pos, eol - pos);
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string name = line.substr(0, colon);
            for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (name == "sec-websocket-key") {
                ws_key = trimWs(line.substr(colon + 1));
            }
        }
        pos = eol + 2;
    }

    s.rx_buf.clear();
    if (ws_key.empty()) {
        s.client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
        s.client.stop();
        s.active = false;
        return false;
    }

    std::string accept = crypto::webSocketAcceptKey(ws_key);
    std::string resp =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
    s.client.write(reinterpret_cast<const uint8_t*>(resp.data()), resp.size());
    s.handshake_done = true;
    return true;
}

void WsHub::drainFrames(Slot& s) {
    // Non-blocking drain for ping/pong/close control frames.
    while (s.client.available() >= 2) {
        uint8_t b0 = static_cast<uint8_t>(s.client.read());
        uint8_t b1 = static_cast<uint8_t>(s.client.read());
        uint8_t opcode = b0 & 0x0F;
        bool masked = (b1 & 0x80) != 0;
        uint64_t plen = b1 & 0x7F;
        if (plen == 126) {
            if (s.client.available() < 2) break;
            plen = (static_cast<uint64_t>(s.client.read()) << 8) | static_cast<uint64_t>(s.client.read());
        } else if (plen == 127) {
            s.client.stop();
            s.active = false;
            return;
        }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (s.client.available() < 4) break;
            for (int i = 0; i < 4; ++i) mask[i] = static_cast<uint8_t>(s.client.read());
        }
        if (plen > 512) {
            // Discard oversized client frame
            for (uint64_t i = 0; i < plen && s.client.available(); ++i) s.client.read();
            continue;
        }
        uint8_t payload[512];
        size_t got = 0;
        uint32_t start_wait = millis();
        while (got < plen && (millis() - start_wait) < 15) {
            if (s.client.available()) {
                uint8_t ch = static_cast<uint8_t>(s.client.read());
                payload[got] = masked ? (ch ^ mask[got % 4]) : ch;
                ++got;
            }
        }
        if (opcode == 0x08) {  // Close
            sendFrame(s.client, 0x08, nullptr, 0);
            s.client.stop();
            s.active = false;
            return;
        }
        if (opcode == 0x09) {  // Ping -> Pong
            sendFrame(s.client, 0x0A, payload, got);
        }
    }
}

bool WsHub::sendFrame(WiFiClient& c, uint8_t opcode, const uint8_t* payload, size_t len) {
    if (!c.connected()) return false;
    uint8_t hdr[4];
    size_t hdr_len = 2;
    hdr[0] = static_cast<uint8_t>(0x80 | (opcode & 0x0F));
    if (len < 126) {
        hdr[1] = static_cast<uint8_t>(len);
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        hdr[3] = static_cast<uint8_t>(len & 0xFF);
        hdr_len = 4;
    } else {
        return false;
    }
    if (c.write(hdr, hdr_len) != hdr_len) return false;
    if (len > 0 && payload) {
        if (c.write(payload, len) != len) return false;
    }
    return true;
}

void WsHub::broadcastText(const std::string& text) {
    for (auto& s : slots_) {
        if (s.active && s.handshake_done) {
            if (!sendFrame(s.client, 0x01, reinterpret_cast<const uint8_t*>(text.data()), text.size())) {
                s.client.stop();
                s.active = false;
            }
        }
    }
}

uint32_t WsHub::clientCount() const {
    uint32_t count = 0;
    for (const auto& s : slots_) {
        if (s.active && s.handshake_done) ++count;
    }
    return count;
}

}  // namespace dargy

#endif
