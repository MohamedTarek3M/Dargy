#pragma once

#include "../api/api_router.h"

#ifdef ARDUINO

#include <WebServer.h>
#include <cstdint>
#include <vector>

namespace dargy {

class WebServerManager {
public:
    WebServerManager(ApiRouter& router, uint16_t port = 80);

    void begin();
    void loop();
    uint32_t requestCount() const { return request_count_; }

private:
    ApiRouter& router_;
    WebServer server_;
    uint32_t request_count_ = 0;

    // Bounded upload scratch buffer for multipart/form-data image uploads
    std::vector<uint8_t> upload_buf_;
    bool upload_overflow_ = false;
    uint32_t upload_max_bytes_ = 122880;

    HttpRequest buildHttpRequest(bool include_plain_as_binary = false);
    void sendHttpResponse(const HttpResponse& resp);
    void handleStaticOrNotFound();
    void handleUploadChunk(uint32_t max_bytes);
    bool tryServeLittleFsAsset(const std::string& fs_path, const char* content_type, bool gzipped);
};

}  // namespace dargy

#endif
