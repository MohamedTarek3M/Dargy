#pragma once

#include "../config/board_config.h"
#include "../config/config_manager.h"
#include "../diagnostics/diagnostics_manager.h"
#include "../inventory/inventory_types.h"
#include "../sensors/sensor_types.h"
#include "../storage/storage_manager.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dargy {

struct HttpRequest {
    std::string method;
    std::string path;
    std::map<std::string, std::string> query;
    std::map<std::string, std::string> headers;  // lowercase keys
    std::string body;
    std::vector<uint8_t> binary_body;

    std::string header(const std::string& lower_key) const;
    std::string queryParam(const std::string& key, const std::string& fallback = "") const;
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    std::vector<uint8_t> binary_body;
    bool is_binary = false;
};

// Runtime callbacks into firmware services (implemented by MainController / TestHarness)
struct RuntimeActions {
    std::function<uint64_t()> now_ms;
    std::function<uint64_t()> unix_or_uptime_s;
    std::function<SensorSnapshot(const std::string& drawer_id)> get_snapshot;
    std::function<std::vector<WeightSample>(const std::string& drawer_id)> get_weight_history;
    std::function<SystemDiagnostics()> get_diagnostics;
    std::function<CameraDeviceState()> get_camera_state;
    std::function<void(const CameraDeviceState&)> update_camera_state;

    std::function<bool(const std::string& drawer_id, bool force, std::string& err)> do_tare;
    std::function<bool(const std::string& drawer_id, float known_g, std::string& err)> do_calibrate;
    std::function<bool(const std::string& drawer_id, bool on, uint8_t brightness, std::string& err)> do_lighting;
    std::function<void(const std::string& drawer_id)> do_refresh;
    std::function<bool(const std::string& drawer_id, const std::string& trigger, std::string& req_id, std::string& err)> request_capture;
    std::function<void()> on_wifi_config_changed;
    std::function<void(const std::string& event_name, const std::string& payload_json)> broadcast_ws;
    std::function<void(const CaptureRecord& cap, RecognitionRecord& out_rec)> run_recognition;
    std::function<bool(const std::string& body, std::string& err)> apply_sim_state;
    std::function<void(const std::string& req_id)> mark_capture_uploaded;
    std::function<bool()> is_external_cv_available;
};

class ApiRouter {
public:
    ApiRouter(ConfigManager& cfg, StorageManager& storage, RuntimeActions actions);

    HttpResponse handle(const HttpRequest& req);

    // Exposes helper for WS initial snapshot generation
    std::string buildDashboardJson() const;
    std::string buildTelemetryWsJson(const std::string& drawer_id) const;

private:
    ConfigManager& cfg_;
    StorageManager& storage_;
    RuntimeActions actions_;
    uint16_t ws_port_ = 81;
    uint32_t next_item_seq_ = 1;
    std::vector<std::string> recent_request_ids_;

    static HttpResponse jsonError(int status, const std::string& code, const std::string& message);
    static HttpResponse jsonOk(const std::string& body, int status = 200);

    bool authorizeDashboard(const HttpRequest& req, HttpResponse& err_resp) const;
    bool authorizeCamera(const HttpRequest& req, HttpResponse& err_resp) const;
    bool isDuplicateRequestId(const std::string& req_id) const;
    void rememberRequestId(const std::string& req_id);

    HttpResponse handleHealth();
    HttpResponse handleDashboard();
    HttpResponse handleDiagnostics();
    HttpResponse handleDrawersList();
    HttpResponse handleDrawerGet(const std::string& id);
    HttpResponse handleDrawerWeight(const std::string& id);
    HttpResponse handleDrawerStatus(const std::string& id);
    HttpResponse handleDrawerTare(const std::string& id, const HttpRequest& req);
    HttpResponse handleDrawerCalibrate(const std::string& id, const HttpRequest& req);
    HttpResponse handleDrawerLighting(const std::string& id, const HttpRequest& req);
    HttpResponse handleDrawerRefresh(const std::string& id);

    HttpResponse handleInventoryList(const HttpRequest& req);
    HttpResponse handleInventoryCreate(const HttpRequest& req);
    HttpResponse handleInventoryUpdate(const std::string& id, const HttpRequest& req);
    HttpResponse handleInventoryDelete(const std::string& id);
    HttpResponse handleInventoryVerify(const std::string& id, const HttpRequest& req);
    HttpResponse handleInventoryRefUpload(const std::string& id, const HttpRequest& req);
    HttpResponse handleInventoryRefGet(const std::string& id);

    HttpResponse handleDeviceRegister(const HttpRequest& req);
    HttpResponse handleDeviceTelemetry(const HttpRequest& req);
    HttpResponse handleCameraStatus();
    HttpResponse handleCameraCapture(const HttpRequest& req);
    HttpResponse handleCameraUpload(const HttpRequest& req);
    HttpResponse handleCameraLatest();
    HttpResponse handleCameraCaptureById(const std::string& id);
    HttpResponse handleRecognitionHistory();
    HttpResponse handleRecognitionVerify(const std::string& id, const HttpRequest& req);

    HttpResponse handleEvents(const HttpRequest& req);
    HttpResponse handleSettingsGet();
    HttpResponse handleSettingsPut(const HttpRequest& req);
    HttpResponse handleBackup();
    HttpResponse handleRestore(const HttpRequest& req);
    HttpResponse handleSimState(const HttpRequest& req);
};

}  // namespace dargy
