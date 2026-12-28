#pragma once

#include "../api/api_router.h"

#ifdef ARDUINO

#include <WebServer.h>
#include <WiFiClient.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace dargy {

struct OtaCallbacks {
    std::function<bool(const std::string& token)> authorize_dashboard;
    std::function<std::string()> get_cam_ip;
    std::function<std::string()> get_cam_token;
    std::function<void(const std::string& event_type, const std::string& detail)> log_event;
};

class WebServerManager {
public:
    WebServerManager(ApiRouter& router, uint16_t port = 80);

    void setOtaCallbacks(OtaCallbacks cb) { ota_cb_ = std::move(cb); }
    void begin();
    void loop();
    uint32_t requestCount() const { return request_count_; }

private:
    ApiRouter& router_;
    WebServer server_;
    OtaCallbacks ota_cb_;
    uint32_t request_count_ = 0;

    // Bounded upload scratch buffer for multipart/form-data image uploads
    std::vector<uint8_t> upload_buf_;
    bool upload_overflow_ = false;
    uint32_t upload_max_bytes_ = 122880;

    // Main ESP32 self-OTA state (streaming straight to inactive OTA partition)
    bool ota_auth_ok_ = false;
    bool ota_header_checked_ = false;
    bool ota_started_ = false;
    bool ota_ok_ = false;
    int ota_http_status_ = 400;
    size_t ota_bytes_ = 0;
    std::string ota_error_;

    // ESP32-CAM streaming proxy OTA state (zero full-binary RAM buffering)
    WiFiClient cam_ota_client_;
    bool cam_ota_auth_ok_ = false;
    bool cam_ota_header_checked_ = false;
    bool cam_ota_started_ = false;
    bool cam_ota_ok_ = false;
    int cam_ota_http_status_ = 400;
    size_t cam_ota_expected_size_ = 0;
    size_t cam_ota_bytes_ = 0;
    std::string cam_ota_target_ip_;
    std::string cam_ota_tail_;
    std::string cam_ota_error_;

    std::string extractDashboardToken();
    void sendOtaError(int status, const char* code, const std::string& message);
    void handleMainOtaUpload();
    void handleMainOtaDone();
    void handleCamOtaUpload();
    void handleCamOtaDone();
    void resetCamOtaSocket();

    HttpRequest buildHttpRequest(bool include_plain_as_binary = false);
    void sendHttpResponse(const HttpResponse& resp);
    void handleStaticOrNotFound();
    void handleUploadChunk(uint32_t max_bytes);
    bool tryServeLittleFsAsset(const std::string& fs_path, const char* content_type, bool gzipped);
};

}  // namespace dargy

#endif
