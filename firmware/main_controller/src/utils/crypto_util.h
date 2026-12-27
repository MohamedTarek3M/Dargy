#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace dargy::crypto {

// RFC 3174 SHA-1 (used strictly for RFC-6455 WebSocket Sec-WebSocket-Accept)
std::array<uint8_t, 20> sha1(const uint8_t* data, size_t len);
std::array<uint8_t, 20> sha1(const std::string& data);

// FIPS 180-4 SHA-256 (used for PIN/token verification without storing plaintext)
std::array<uint8_t, 32> sha256(const uint8_t* data, size_t len);
std::string sha256Hex(const std::string& data);

// RFC 4648 Base64 encode
std::string base64Encode(const uint8_t* data, size_t len);

// Constant-time string comparison for auth tokens
bool constantTimeEqual(const std::string& a, const std::string& b);

// Compute WebSocket Sec-WebSocket-Accept header value from client key
std::string webSocketAcceptKey(const std::string& client_key);

// Validates JPEG binary framing (SOI FF D8, EOI FF D9) and non-zero size
bool isValidJpegBuffer(const uint8_t* data, size_t len);

}  // namespace dargy::crypto
