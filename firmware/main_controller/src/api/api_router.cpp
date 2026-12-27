#include "api_router.h"

#include "../utils/crypto_util.h"
#include "../utils/mini_json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace dargy {

namespace {

std::string toLower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string extractBearer(const HttpRequest& req) {
    std::string auth = req.header("authorization");
    if (auth.size() > 7 && toLower(auth.substr(0, 7)) == "bearer ") {
        return auth.substr(7);
    }
    return req.header("x-dargy-token");
}

bool startsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

std::string HttpRequest::header(const std::string& lower_key) const {
    auto it = headers.find(toLower(lower_key));
    return it == headers.end() ? "" : it->second;
}

std::string HttpRequest::queryParam(const std::string& key, const std::string& fallback) const {
    auto it = query.find(key);
    return it == query.end() ? fallback : it->second;
}

ApiRouter::ApiRouter(ConfigManager& cfg, StorageManager& storage, RuntimeActions actions)
    : cfg_(cfg), storage_(storage), actions_(std::move(actions)) {
    for (const auto& it : storage_.items()) {
        if (startsWith(it.id, "item-")) {
            int n = std::atoi(it.id.c_str() + 5);
            if (n >= static_cast<int>(next_item_seq_)) next_item_seq_ = static_cast<uint32_t>(n + 1);
        }
    }
}

HttpResponse ApiRouter::jsonError(int status, const std::string& code, const std::string& message) {
    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("ok", false);
    jb.key("error");
    jb.beginObject();
    jb.keyValue("code", code);
    jb.keyValue("message", message);
    jb.endObject();
    jb.endObject();
    HttpResponse r;
    r.status = status;
    r.content_type = "application/json";
    r.body = jb.take();
    return r;
}

HttpResponse ApiRouter::jsonOk(const std::string& body, int status) {
    HttpResponse r;
    r.status = status;
    r.content_type = "application/json";
    r.body = body;
    return r;
}

bool ApiRouter::authorizeDashboard(const HttpRequest& req, HttpResponse& err_resp) const {
    if (cfg_.verifyDashboardToken(extractBearer(req))) {
        return true;
    }
    err_resp = jsonError(401, "UNAUTHORIZED", "Missing or invalid dashboard authorization token");
    return false;
}

bool ApiRouter::authorizeCamera(const HttpRequest& req, HttpResponse& err_resp) const {
    std::string dev_id = req.header("x-device-id");
    std::string dev_tok = req.header("x-device-token");
    if (cfg_.verifyCameraCredentials(dev_id, dev_tok)) {
        return true;
    }
    err_resp = jsonError(401, "DEVICE_UNAUTHORIZED", "Invalid X-Device-ID or X-Device-Token");
    return false;
}

bool ApiRouter::isDuplicateRequestId(const std::string& req_id) const {
    if (req_id.empty()) return false;
    return std::find(recent_request_ids_.begin(), recent_request_ids_.end(), req_id) !=
           recent_request_ids_.end();
}

void ApiRouter::rememberRequestId(const std::string& req_id) {
    if (req_id.empty()) return;
    recent_request_ids_.push_back(req_id);
    if (recent_request_ids_.size() > 24) {
        recent_request_ids_.erase(recent_request_ids_.begin());
    }
}

HttpResponse ApiRouter::handle(const HttpRequest& req) {
    if (req.body.size() > storage_limits::MAX_JSON_BODY && req.path != "/api/camera/upload" &&
        !endsWith(req.path, "/reference")) {
        return jsonError(413, "PAYLOAD_TOO_LARGE", "JSON body exceeds 8 KB limit");
    }

    const std::string& p = req.path;
    const std::string& m = req.method;

    // System & Dashboard
    if (m == "GET" && p == "/api/health") return handleHealth();
    if (m == "GET" && p == "/api/dashboard") return handleDashboard();
    if (m == "GET" && p == "/api/diagnostics") return handleDiagnostics();

    // Drawers
    if (m == "GET" && p == "/api/drawers") return handleDrawersList();
    if (startsWith(p, "/api/drawers/")) {
        std::string rest = p.substr(13);
        size_t slash = rest.find('/');
        std::string drawer_id = (slash == std::string::npos) ? rest : rest.substr(0, slash);
        std::string sub = (slash == std::string::npos) ? "" : rest.substr(slash);

        if (m == "GET" && sub.empty()) return handleDrawerGet(drawer_id);
        if (m == "GET" && sub == "/weight") return handleDrawerWeight(drawer_id);
        if (m == "GET" && sub == "/status") return handleDrawerStatus(drawer_id);
        if (m == "POST" && sub == "/tare") return handleDrawerTare(drawer_id, req);
        if (m == "POST" && sub == "/calibrate") return handleDrawerCalibrate(drawer_id, req);
        if (m == "POST" && sub == "/lighting") return handleDrawerLighting(drawer_id, req);
        if (m == "POST" && sub == "/refresh") return handleDrawerRefresh(drawer_id);
    }

    // Inventory
    if (m == "GET" && p == "/api/inventory") return handleInventoryList(req);
    if (m == "POST" && p == "/api/inventory") return handleInventoryCreate(req);
    if (startsWith(p, "/api/inventory/")) {
        std::string rest = p.substr(15);
        size_t slash = rest.find('/');
        std::string item_id = (slash == std::string::npos) ? rest : rest.substr(0, slash);
        std::string sub = (slash == std::string::npos) ? "" : rest.substr(slash);

        if (m == "PUT" && sub.empty()) return handleInventoryUpdate(item_id, req);
        if (m == "DELETE" && sub.empty()) return handleInventoryDelete(item_id);
        if (m == "POST" && sub == "/verify") return handleInventoryVerify(item_id, req);
        if (m == "POST" && sub == "/reference") return handleInventoryRefUpload(item_id, req);
        if (m == "GET" && sub == "/reference") return handleInventoryRefGet(item_id);
    }

    // Camera & Devices
    if (m == "POST" && p == "/api/devices/register") return handleDeviceRegister(req);
    if (m == "POST" && p == "/api/devices/telemetry") return handleDeviceTelemetry(req);
    if (m == "GET" && p == "/api/camera/status") return handleCameraStatus();
    if (m == "POST" && p == "/api/camera/capture") return handleCameraCapture(req);
    if (m == "POST" && p == "/api/camera/upload") return handleCameraUpload(req);
    if (m == "GET" && p == "/api/camera/latest.jpg") return handleCameraLatest();
    if (m == "GET" && startsWith(p, "/api/camera/captures/") && endsWith(p, ".jpg")) {
        std::string id = p.substr(21, p.size() - 21 - 4);
        return handleCameraCaptureById(id);
    }

    // Recognition
    if (m == "GET" && p == "/api/recognition/history") return handleRecognitionHistory();
    if (m == "POST" && startsWith(p, "/api/recognition/") && endsWith(p, "/verify")) {
        std::string id = p.substr(17, p.size() - 17 - 7);
        return handleRecognitionVerify(id, req);
    }

    // Events, Settings, Backup, Simulation
    if (m == "GET" && p == "/api/events") return handleEvents(req);
    if (m == "GET" && p == "/api/settings") return handleSettingsGet();
    if (m == "PUT" && p == "/api/settings") return handleSettingsPut(req);
    if (m == "GET" && p == "/api/backup") return handleBackup();
    if (m == "POST" && p == "/api/restore") return handleRestore(req);
    if (m == "POST" && p == "/api/sim/state") return handleSimState(req);

    return jsonError(404, "NOT_FOUND", "Endpoint not found");
}

HttpResponse ApiRouter::handleHealth() {
    auto diag = actions_.get_diagnostics ? actions_.get_diagnostics() : SystemDiagnostics{};
    const auto& cfg = cfg_.config();
    json::Builder jb(512);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("device_name", cfg.device_name);
    jb.keyValue("firmware_version", FIRMWARE_VERSION);
    jb.keyValue("uptime_ms", diag.uptime_ms);
    jb.keyValue("free_heap", diag.free_heap);
    jb.keyValue("storage_healthy", storage_.isHealthy());
    jb.keyValue("simulation_mode", cfg.sensor.simulation_mode);
    jb.key("power");
    jb.beginObject();
    jb.keyValue("monitoring_available", DARGY_HAS_BATTERY_MONITOR != 0);
    jb.keyNull("battery_percent");
    jb.keyNull("voltage_v");
    jb.keyValue("note", "No battery voltage/current sensing hardware attached");
    jb.endObject();
    jb.endObject();
    return jsonOk(jb.take());
}

std::string ApiRouter::buildDashboardJson() const {
    auto diag = actions_.get_diagnostics ? actions_.get_diagnostics() : SystemDiagnostics{};
    auto cam = actions_.get_camera_state ? actions_.get_camera_state() : CameraDeviceState{};
    auto snap = actions_.get_snapshot ? actions_.get_snapshot(DEFAULT_DRAWER_ID) : SensorSnapshot{};

    int64_t total_qty = 0;
    uint32_t needs_verify_count = 0;
    for (const auto& it : storage_.items()) {
        total_qty += it.quantity;
        if (it.needs_verification) ++needs_verify_count;
    }

    const auto* d = storage_.findDrawer(DEFAULT_DRAWER_ID);
    const auto* latest_cap = storage_.latestCapture();

    json::Builder jb(2048);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("ts", actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL);
    jb.keyValue("ws_port", static_cast<int>(ws_port_));
    jb.keyValue("simulation_mode", cfg_.config().sensor.simulation_mode);
    jb.keyValue("source", snap.simulated ? "simulated" : "hardware");

    jb.key("summary");
    jb.beginObject();
    jb.keyValue("registered_item_types", static_cast<int>(storage_.items().size()));
    jb.keyValue("total_estimated_quantity", total_qty);
    jb.keyValue("measured_weight_g", static_cast<double>(snap.weight_g), 2);
    jb.keyValue("net_weight_g", static_cast<double>(snap.net_weight_g), 2);
    jb.keyValue("needs_verification_count", needs_verify_count);
    jb.endObject();

    jb.key("system");
    jb.beginObject();
    jb.keyValue("esp32_online", true);
    jb.keyValue("wifi_mode", diag.wifi_mode);
    jb.keyValue("sta_connected", diag.wifi_sta_connected);
    jb.keyValue("ap_active", diag.wifi_ap_active);
    jb.keyValue("ip", diag.active_ip);
    jb.keyValue("mdns", cfg_.config().network.mdns_host + ".local");
    jb.keyValue("rssi", static_cast<int>(diag.wifi_rssi));
    jb.keyValue("free_heap", diag.free_heap);
    jb.keyValue("storage_healthy", storage_.isHealthy());
    jb.keyValue("battery_monitoring_available", DARGY_HAS_BATTERY_MONITOR != 0);
    jb.endObject();

    jb.key("camera");
    jb.beginObject();
    jb.keyValue("online", cam.online);
    jb.keyValue("registered", cam.registered);
    jb.keyValue("device_id", cam.device_id);
    jb.keyValue("last_error", cam.last_error);
    jb.keyValue("latest_image_url", latest_cap ? "/api/camera/latest.jpg" : "");
    jb.keyValue("last_capture_ts", latest_cap ? latest_cap->ts : 0ULL);
    jb.keyValue("external_cv_enabled", cfg_.config().camera.external_cv_enabled);
    jb.keyValue("external_cv_available",
                actions_.is_external_cv_available ? actions_.is_external_cv_available() : false);
    jb.endObject();

    jb.key("drawer");
    jb.beginObject();
    jb.keyValue("id", d ? d->id : DEFAULT_DRAWER_ID);
    jb.keyValue("name", d ? d->name : DEFAULT_DRAWER_NAME);
    jb.keyValue("open", snap.drawer_open);
    jb.keyValue("stable", snap.stable);
    jb.keyValue("sensor_connected", snap.sensor_connected);
    jb.keyValue("sensor_health", sensorHealthToString(snap.health));
    jb.keyValue("led_on", snap.led_on);
    jb.keyValue("led_brightness", static_cast<int>(snap.led_brightness));
    jb.keyValue("active_item_id", d ? d->active_item_id : "");
    jb.keyValue("last_activity_ts", d ? d->last_activity_ts : 0ULL);
    jb.endObject();

    jb.key("recent_events");
    jb.beginArray();
    const auto& evts = storage_.events();
    size_t count = std::min<size_t>(5, evts.size());
    for (size_t i = 0; i < count; ++i) {
        const auto& e = evts[evts.size() - 1 - i];
        jb.beginObject();
        jb.keyValue("id", e.id);
        jb.keyValue("ts", e.ts);
        jb.keyValue("type", e.type);
        jb.keyValue("source", e.source);
        jb.keyValue("detail", e.detail);
        jb.endObject();
    }
    jb.endArray();

    jb.endObject();
    return jb.take();
}

std::string ApiRouter::buildTelemetryWsJson(const std::string& drawer_id) const {
    auto snap = actions_.get_snapshot ? actions_.get_snapshot(drawer_id) : SensorSnapshot{};
    auto cam = actions_.get_camera_state ? actions_.get_camera_state() : CameraDeviceState{};
    json::Builder jb(384);
    jb.beginObject();
    jb.keyValue("event", "telemetry");
    jb.keyValue("ts", snap.ts_ms);
    jb.keyValue("source", snap.simulated ? "simulated" : "hardware");
    jb.keyValue("drawer_id", drawer_id);
    jb.keyValue("weight_g", static_cast<double>(snap.weight_g), 2);
    jb.keyValue("net_weight_g", static_cast<double>(snap.net_weight_g), 2);
    jb.keyValue("raw", static_cast<int64_t>(snap.raw_reading));
    jb.keyValue("stable", snap.stable);
    jb.keyValue("sensor_connected", snap.sensor_connected);
    jb.keyValue("health", sensorHealthToString(snap.health));
    jb.keyValue("drawer_open", snap.drawer_open);
    jb.keyValue("led_on", snap.led_on);
    jb.keyValue("led_brightness", static_cast<int>(snap.led_brightness));
    jb.keyValue("camera_online", cam.online);
    jb.endObject();
    return jb.take();
}

HttpResponse ApiRouter::handleDashboard() {
    return jsonOk(buildDashboardJson());
}

HttpResponse ApiRouter::handleDiagnostics() {
    auto diag = actions_.get_diagnostics ? actions_.get_diagnostics() : SystemDiagnostics{};
    json::Builder jb(640);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("uptime_ms", diag.uptime_ms);
    jb.keyValue("free_heap", diag.free_heap);
    jb.keyValue("min_free_heap", diag.min_free_heap);
    jb.keyValue("max_alloc_heap", diag.max_alloc_heap);
    jb.keyValue("littlefs_total_bytes", diag.littlefs_total);
    jb.keyValue("littlefs_used_bytes", diag.littlefs_used);
    jb.keyValue("storage_healthy", storage_.isHealthy());
    jb.keyValue("corruption_recovered", storage_.recoveredFromCorruption());
    jb.keyValue("wifi_mode", diag.wifi_mode);
    jb.keyValue("sta_connected", diag.wifi_sta_connected);
    jb.keyValue("ap_active", diag.wifi_ap_active);
    jb.keyValue("ip", diag.active_ip);
    jb.keyValue("wifi_rssi", static_cast<int>(diag.wifi_rssi));
    jb.keyValue("ws_clients", diag.ws_clients);
    jb.keyValue("http_requests", diag.http_requests);
    jb.keyValue("reset_reason", diag.reset_reason);
    jb.keyValue("last_error_code", diag.last_error_code);
    jb.keyValue("last_error_msg", diag.last_error_msg);
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleDrawersList() {
    json::Builder jb(512);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.key("drawers");
    jb.beginArray();
    for (const auto& d : storage_.drawers()) {
        auto snap = actions_.get_snapshot ? actions_.get_snapshot(d.id) : SensorSnapshot{};
        jb.beginObject();
        jb.keyValue("id", d.id);
        jb.keyValue("name", d.name);
        jb.keyValue("open", snap.drawer_open);
        jb.keyValue("weight_g", static_cast<double>(snap.weight_g), 2);
        jb.keyValue("stable", snap.stable);
        jb.keyValue("sensor_connected", snap.sensor_connected);
        jb.keyValue("active_item_id", d.active_item_id);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleDrawerGet(const std::string& id) {
    const auto* d = storage_.findDrawer(id);
    if (!d) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");

    auto snap = actions_.get_snapshot ? actions_.get_snapshot(id) : SensorSnapshot{};
    const auto* active_item = d->active_item_id.empty() ? nullptr : storage_.findItem(d->active_item_id);
    const auto* cap = d->last_capture_id.empty() ? storage_.latestCapture() : storage_.findCapture(d->last_capture_id);

    json::Builder jb(768);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("id", d->id);
    jb.keyValue("name", d->name);
    jb.keyValue("source", snap.simulated ? "simulated" : "hardware");
    jb.keyValue("measured_weight_g", static_cast<double>(snap.weight_g), 2);
    jb.keyValue("empty_container_g", static_cast<double>(d->empty_container_g), 2);
    jb.keyValue("net_weight_g", static_cast<double>(snap.net_weight_g), 2);
    jb.keyValue("raw_reading", static_cast<int64_t>(snap.raw_reading));
    jb.keyValue("filtered_raw", static_cast<int64_t>(snap.filtered_raw));
    jb.keyValue("calibrated", snap.calibrated);
    jb.keyValue("stable", snap.stable);
    jb.keyValue("sensor_connected", snap.sensor_connected);
    jb.keyValue("sensor_health", sensorHealthToString(snap.health));
    jb.keyValue("open", snap.drawer_open);
    jb.keyValue("led_on", snap.led_on);
    jb.keyValue("led_brightness", static_cast<int>(snap.led_brightness));
    jb.keyValue("last_sensor_update_ms", snap.ts_ms);
    jb.keyValue("last_capture_id", cap ? cap->id : "");
    jb.keyValue("last_capture_ts", cap ? cap->ts : 0ULL);
    jb.keyValue("active_item_id", d->active_item_id);
    jb.keyValue("estimated_item_count", active_item ? active_item->quantity : 0);
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleDrawerWeight(const std::string& id) {
    if (!storage_.findDrawer(id)) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");
    auto snap = actions_.get_snapshot ? actions_.get_snapshot(id) : SensorSnapshot{};
    auto hist = actions_.get_weight_history ? actions_.get_weight_history(id) : std::vector<WeightSample>{};

    json::Builder jb(1536);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("drawer_id", id);
    jb.keyValue("source", snap.simulated ? "simulated" : "hardware");
    jb.keyValue("weight_g", static_cast<double>(snap.weight_g), 2);
    jb.keyValue("raw", static_cast<int64_t>(snap.raw_reading));
    jb.keyValue("stable", snap.stable);
    jb.keyValue("sensor_connected", snap.sensor_connected);
    jb.key("samples");
    jb.beginArray();
    for (const auto& s : hist) {
        jb.beginObject();
        jb.keyValue("ts_ms", s.ts_ms);
        jb.keyValue("raw", static_cast<int64_t>(s.raw));
        jb.keyValue("weight_g", static_cast<double>(s.weight_g), 2);
        jb.keyValue("stable", s.stable);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleDrawerStatus(const std::string& id) {
    if (!storage_.findDrawer(id)) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");
    return jsonOk(buildTelemetryWsJson(id));
}

HttpResponse ApiRouter::handleDrawerTare(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;
    if (!storage_.findDrawer(id)) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");

    bool force = false;
    if (!req.body.empty()) {
        json::Value v;
        if (json::parse(req.body, v) && v.isObject()) {
            force = v.getBool("force", false);
        }
    }
    std::string err;
    if (!actions_.do_tare || !actions_.do_tare(id, force, err)) {
        return jsonError(409, "TARE_FAILED", err.empty() ? "Tare unavailable" : err);
    }
    return jsonOk("{\"ok\":true,\"action\":\"tare\"}");
}

HttpResponse ApiRouter::handleDrawerCalibrate(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;
    if (!storage_.findDrawer(id)) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");

    json::Value body;
    std::string perr;
    if (!json::parse(req.body, body, &perr) || !body.isObject()) {
        return jsonError(400, "INVALID_JSON", perr.empty() ? "Expected JSON object" : perr);
    }
    double known_g = body.getDouble("known_weight_g", 0.0);
    if (known_g <= 0.5 || known_g > 5000.0) {
        return jsonError(400, "VALIDATION_ERROR", "known_weight_g must be between 0.5 and 5000.0");
    }
    std::string err;
    if (!actions_.do_calibrate || !actions_.do_calibrate(id, static_cast<float>(known_g), err)) {
        return jsonError(409, "CALIBRATION_FAILED", err.empty() ? "Calibration unavailable" : err);
    }
    json::Builder jb(192);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("calibration_factor", static_cast<double>(cfg_.config().sensor.calibration_factor), 3);
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleDrawerLighting(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;
    if (!storage_.findDrawer(id)) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");

    json::Value body;
    std::string perr;
    if (!json::parse(req.body, body, &perr) || !body.isObject()) {
        return jsonError(400, "INVALID_JSON", perr);
    }
    bool on = body.getBool("on", true);
    int64_t br = body.getInt("brightness", cfg_.config().lighting.default_brightness);
    if (br < 0 || br > 100) {
        return jsonError(400, "VALIDATION_ERROR", "brightness must be 0..100");
    }
    std::string err;
    if (!actions_.do_lighting || !actions_.do_lighting(id, on, static_cast<uint8_t>(br), err)) {
        return jsonError(409, "LIGHTING_FAILED", err.empty() ? "Lighting unavailable" : err);
    }
    return jsonOk("{\"ok\":true}");
}

HttpResponse ApiRouter::handleDrawerRefresh(const std::string& id) {
    if (!storage_.findDrawer(id)) return jsonError(404, "DRAWER_NOT_FOUND", "Drawer not found");
    if (actions_.do_refresh) actions_.do_refresh(id);
    return handleDrawerGet(id);
}

HttpResponse ApiRouter::handleInventoryList(const HttpRequest& req) {
    std::string search = toLower(req.queryParam("search"));
    std::string cat = req.queryParam("category");
    std::string drawer_id = req.queryParam("drawer_id");

    json::Builder jb(1536);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.key("items");
    jb.beginArray();
    for (const auto& it : storage_.items()) {
        if (!drawer_id.empty() && it.drawer_id != drawer_id) continue;
        if (!cat.empty() && it.category != cat) continue;
        if (!search.empty()) {
            std::string hay = toLower(it.name + " " + it.description + " " + it.category);
            if (hay.find(search) == std::string::npos) continue;
        }
        jb.beginObject();
        jb.keyValue("id", it.id);
        jb.keyValue("drawer_id", it.drawer_id);
        jb.keyValue("name", it.name);
        jb.keyValue("category", it.category);
        jb.keyValue("description", it.description);
        jb.keyValue("quantity", static_cast<int>(it.quantity));
        jb.keyValue("unit_weight_g", static_cast<double>(it.unit_weight_g), 3);
        jb.keyValue("measured_weight_g", static_cast<double>(it.measured_weight_g), 2);
        jb.keyValue("min_threshold", static_cast<int>(it.min_threshold));
        if (it.ref_image_path.empty()) jb.keyNull("ref_image_url");
        else jb.keyValue("ref_image_url", "/api/inventory/" + it.id + "/reference");
        jb.keyValue("confidence", static_cast<double>(it.confidence), 2);
        jb.keyValue("source", it.source);
        jb.keyValue("needs_verification", it.needs_verification);
        jb.keyValue("updated_at", it.updated_at);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleInventoryCreate(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    json::Value body;
    std::string perr;
    if (!json::parse(req.body, body, &perr) || !body.isObject()) {
        return jsonError(400, "INVALID_JSON", perr);
    }

    ItemRecord it;
    char id_buf[24];
    std::snprintf(id_buf, sizeof(id_buf), "item-%04lu", static_cast<unsigned long>(next_item_seq_++));
    it.id = body.getString("id", id_buf);
    it.drawer_id = body.getString("drawer_id", DEFAULT_DRAWER_ID);
    if (!storage_.findDrawer(it.drawer_id)) {
        return jsonError(400, "VALIDATION_ERROR", "Unknown drawer_id");
    }
    it.name = body.getString("name");
    it.category = body.getString("category", "Miscellaneous");
    it.description = body.getString("description", "");
    it.quantity = static_cast<int32_t>(std::max<int64_t>(0, body.getInt("quantity", 0)));
    it.unit_weight_g = static_cast<float>(std::max(0.0, body.getDouble("unit_weight_g", 0.0)));
    it.measured_weight_g = static_cast<float>(std::max(0.0, body.getDouble("measured_weight_g", it.quantity * it.unit_weight_g)));
    it.min_threshold = static_cast<int32_t>(std::max<int64_t>(0, body.getInt("min_threshold", 0)));
    it.source = "user_verified";
    it.confidence = 1.0f;
    it.needs_verification = false;
    it.updated_at = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;

    std::string err;
    if (!storage_.upsertItem(it, &err)) {
        return jsonError(400, "VALIDATION_ERROR", err);
    }
    if (body.getBool("assign_active", false)) {
        if (auto* d = storage_.findDrawer(it.drawer_id)) {
            d->active_item_id = it.id;
            d->updated_at = it.updated_at;
            storage_.saveDrawers();
        }
    }

    EventRecord evt;
    evt.ts = it.updated_at;
    evt.drawer_id = it.drawer_id;
    evt.type = "item_added";
    evt.source = "user";
    evt.item_id = it.id;
    evt.detail = "Registered item: " + it.name + " (qty " + std::to_string(it.quantity) + ")";
    storage_.appendEvent(evt);

    if (actions_.broadcast_ws) {
        actions_.broadcast_ws("inventory_updated", "{\"item_id\":\"" + json::escape(it.id) + "\"}");
    }

    json::Builder jb(192);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("id", it.id);
    jb.endObject();
    return jsonOk(jb.take(), 201);
}

HttpResponse ApiRouter::handleInventoryUpdate(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    auto* existing = storage_.findItem(id);
    if (!existing) return jsonError(404, "ITEM_NOT_FOUND", "Item not found");

    json::Value body;
    std::string perr;
    if (!json::parse(req.body, body, &perr) || !body.isObject()) {
        return jsonError(400, "INVALID_JSON", perr);
    }

    ItemRecord updated = *existing;
    if (body.has("name")) updated.name = body.getString("name", updated.name);
    if (body.has("category")) updated.category = body.getString("category", updated.category);
    if (body.has("description")) updated.description = body.getString("description", updated.description);
    bool manual_qty = false;
    if (body.has("quantity")) {
        int64_t q = body.getInt("quantity", updated.quantity);
        if (q < 0) return jsonError(400, "VALIDATION_ERROR", "quantity must be >= 0");
        manual_qty = (q != updated.quantity);
        updated.quantity = static_cast<int32_t>(q);
        updated.source = "user_verified";
        updated.confidence = 1.0f;
        updated.needs_verification = false;
    }
    if (body.has("unit_weight_g")) {
        double uw = body.getDouble("unit_weight_g", updated.unit_weight_g);
        if (uw < 0.0) return jsonError(400, "VALIDATION_ERROR", "unit_weight_g must be >= 0");
        updated.unit_weight_g = static_cast<float>(uw);
    }
    if (body.has("min_threshold")) {
        updated.min_threshold = static_cast<int32_t>(std::max<int64_t>(0, body.getInt("min_threshold", updated.min_threshold)));
    }
    updated.updated_at = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;

    std::string err;
    if (!storage_.upsertItem(updated, &err)) {
        return jsonError(400, "VALIDATION_ERROR", err);
    }
    if (body.getBool("assign_active", false)) {
        if (auto* d = storage_.findDrawer(updated.drawer_id)) {
            d->active_item_id = updated.id;
            d->updated_at = updated.updated_at;
            storage_.saveDrawers();
        }
    }

    if (manual_qty) {
        EventRecord evt;
        evt.ts = updated.updated_at;
        evt.drawer_id = updated.drawer_id;
        evt.type = "manual_correction";
        evt.source = "user";
        evt.item_id = updated.id;
        evt.detail = "User corrected quantity for " + updated.name + " to " + std::to_string(updated.quantity);
        storage_.appendEvent(evt);
    }
    if (actions_.broadcast_ws) {
        actions_.broadcast_ws("inventory_updated", "{\"item_id\":\"" + json::escape(updated.id) + "\"}");
    }
    return jsonOk("{\"ok\":true}");
}

HttpResponse ApiRouter::handleInventoryDelete(const std::string& id) {
    if (!storage_.deleteItem(id)) {
        return jsonError(404, "ITEM_NOT_FOUND", "Item not found");
    }
    EventRecord evt;
    evt.ts = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    evt.drawer_id = DEFAULT_DRAWER_ID;
    evt.type = "item_removed";
    evt.source = "user";
    evt.item_id = id;
    evt.detail = "Removed item " + id;
    storage_.appendEvent(evt);
    return jsonOk("{\"ok\":true}");
}

HttpResponse ApiRouter::handleInventoryVerify(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    auto* item = storage_.findItem(id);
    if (!item) return jsonError(404, "ITEM_NOT_FOUND", "Item not found");

    if (!req.body.empty()) {
        json::Value body;
        if (json::parse(req.body, body) && body.isObject()) {
            if (body.has("quantity")) {
                item->quantity = static_cast<int32_t>(std::max<int64_t>(0, body.getInt("quantity", item->quantity)));
            }
            if (body.has("category")) {
                item->category = body.getString("category", item->category);
            }
        }
    }
    item->source = "user_verified";
    item->confidence = 1.0f;
    item->needs_verification = false;
    item->updated_at = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    storage_.saveItems();

    EventRecord evt;
    evt.ts = item->updated_at;
    evt.drawer_id = item->drawer_id;
    evt.type = "manual_correction";
    evt.source = "user";
    evt.item_id = item->id;
    evt.detail = "User verified " + item->name + " (qty " + std::to_string(item->quantity) + ")";
    storage_.appendEvent(evt);
    return jsonOk("{\"ok\":true}");
}

HttpResponse ApiRouter::handleInventoryRefUpload(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    std::string out_path;
    std::string err;
    if (!storage_.storeReferenceImage(id, req.binary_body.data(), req.binary_body.size(), out_path, &err)) {
        return jsonError(400, "REFERENCE_UPLOAD_ERROR", err);
    }
    return jsonOk("{\"ok\":true,\"path\":\"" + json::escape(out_path) + "\"}", 201);
}

HttpResponse ApiRouter::handleInventoryRefGet(const std::string& id) {
    const auto* item = storage_.findItem(id);
    if (!item || item->ref_image_path.empty()) {
        return jsonError(404, "NOT_FOUND", "Reference image not found");
    }
    HttpResponse resp;
    if (!storage_.readFileBinary(item->ref_image_path, resp.binary_body)) {
        return jsonError(404, "NOT_FOUND", "Reference image missing on storage");
    }
    resp.status = 200;
    resp.content_type = "image/jpeg";
    resp.is_binary = true;
    return resp;
}

HttpResponse ApiRouter::handleDeviceRegister(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeCamera(req, auth_err)) return auth_err;

    json::Value body;
    std::string perr;
    if (!json::parse(req.body, body, &perr) || !body.isObject()) {
        return jsonError(400, "INVALID_JSON", perr);
    }

    auto cam = actions_.get_camera_state ? actions_.get_camera_state() : CameraDeviceState{};
    cam.device_id = req.header("x-device-id");
    cam.firmware_version = body.getString("firmware_version", "unknown");
    cam.ip_address = body.getString("ip", "");
    cam.camera_model = body.getString("camera_model", "OV2640");
    cam.registered = true;
    cam.online = true;
    cam.last_seen_ms = actions_.now_ms ? actions_.now_ms() : 0ULL;
    cam.last_error.clear();
    if (actions_.update_camera_state) actions_.update_camera_state(cam);

    EventRecord evt;
    evt.ts = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    evt.drawer_id = DEFAULT_DRAWER_ID;
    evt.type = "camera_registered";
    evt.source = "camera";
    evt.detail = "Camera " + cam.device_id + " online at " + cam.ip_address;
    storage_.appendEvent(evt);

    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("drawer_id", DEFAULT_DRAWER_ID);
    jb.keyValue("jpeg_quality", static_cast<int>(cfg_.config().camera.jpeg_quality));
    jb.keyValue("frame_size", cfg_.config().camera.frame_size);
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleDeviceTelemetry(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeCamera(req, auth_err)) return auth_err;

    json::Value body;
    if (!req.body.empty() && (!json::parse(req.body, body) || !body.isObject())) {
        return jsonError(400, "INVALID_JSON", "Malformed telemetry JSON");
    }

    auto cam = actions_.get_camera_state ? actions_.get_camera_state() : CameraDeviceState{};
    cam.device_id = req.header("x-device-id");
    cam.registered = true;
    cam.online = true;
    cam.last_seen_ms = actions_.now_ms ? actions_.now_ms() : 0ULL;
    if (body.isObject()) {
        cam.rssi = static_cast<int32_t>(body.getInt("rssi", cam.rssi));
        cam.free_heap = static_cast<uint32_t>(std::max<int64_t>(0, body.getInt("free_heap", cam.free_heap)));
        cam.free_psram = static_cast<uint32_t>(std::max<int64_t>(0, body.getInt("free_psram", cam.free_psram)));
        cam.last_error = body.getString("last_error", "");
        if (body.has("ip")) cam.ip_address = body.getString("ip", cam.ip_address);
    }
    if (actions_.update_camera_state) actions_.update_camera_state(cam);

    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("capture_requested", cam.capture_pending);
    jb.keyValue("request_id", cam.pending_request_id);
    jb.keyValue("trigger", cam.pending_trigger);
    jb.keyValue("jpeg_quality", static_cast<int>(cfg_.config().camera.jpeg_quality));
    jb.keyValue("frame_size", cfg_.config().camera.frame_size);
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleCameraStatus() {
    auto cam = actions_.get_camera_state ? actions_.get_camera_state() : CameraDeviceState{};
    const auto* latest = storage_.latestCapture();
    uint64_t now = actions_.now_ms ? actions_.now_ms() : 0ULL;
    uint64_t age_ms = cam.registered && now >= cam.last_seen_ms ? (now - cam.last_seen_ms) : 0ULL;

    json::Builder jb(512);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("device_id", cam.device_id);
    jb.keyValue("registered", cam.registered);
    jb.keyValue("online", cam.online);
    jb.keyValue("ip", cam.ip_address);
    jb.keyValue("camera_model", cam.camera_model);
    jb.keyValue("firmware_version", cam.firmware_version);
    jb.keyValue("last_seen_age_ms", age_ms);
    jb.keyValue("rssi", static_cast<int>(cam.rssi));
    jb.keyValue("free_heap", cam.free_heap);
    jb.keyValue("free_psram", cam.free_psram);
    jb.keyValue("last_error", cam.last_error);
    jb.keyValue("capture_pending", cam.capture_pending);
    jb.keyValue("latest_capture_id", latest ? latest->id : "");
    jb.keyValue("latest_capture_ts", latest ? latest->ts : 0ULL);
    jb.keyValue("external_cv_enabled", cfg_.config().camera.external_cv_enabled);
    jb.keyValue("external_cv_available",
                actions_.is_external_cv_available ? actions_.is_external_cv_available() : false);
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleCameraCapture(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    std::string drawer_id = DEFAULT_DRAWER_ID;
    if (!req.body.empty()) {
        json::Value v;
        if (json::parse(req.body, v) && v.isObject()) {
            drawer_id = v.getString("drawer_id", DEFAULT_DRAWER_ID);
        }
    }
    std::string req_id, err;
    if (!actions_.request_capture || !actions_.request_capture(drawer_id, "manual", req_id, err)) {
        return jsonError(503, "CAMERA_UNAVAILABLE", err.empty() ? "Camera offline or capture failed" : err);
    }
    json::Builder jb(192);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("request_id", req_id);
    jb.keyValue("status", "requested");
    jb.endObject();
    return jsonOk(jb.take(), 202);
}

HttpResponse ApiRouter::handleCameraUpload(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeCamera(req, auth_err)) return auth_err;

    std::string req_id = req.header("x-request-id");
    if (isDuplicateRequestId(req_id)) {
        // Already stored on an earlier attempt (e.g. camera retried after a lost reply).
        if (actions_.mark_capture_uploaded) {
            actions_.mark_capture_uploaded(req_id);
        }
        return jsonOk("{\"ok\":true,\"duplicate\":true}");
    }

    std::string drawer_id = req.header("x-drawer-id");
    if (drawer_id.empty()) drawer_id = DEFAULT_DRAWER_ID;
    if (!storage_.findDrawer(drawer_id)) {
        return jsonError(400, "VALIDATION_ERROR", "Unknown X-Drawer-ID");
    }

    std::string trigger = req.header("x-trigger");
    if (trigger.empty()) trigger = "camera_push";

    uint64_t ts = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    std::string cap_id = req_id.empty() ? ("cap-" + std::to_string(ts)) : ("cap-" + req_id);

    CaptureRecord cap;
    std::string err;
    if (!storage_.storeCaptureImage(drawer_id, cap_id, trigger, ts,
                                    req.binary_body.data(), req.binary_body.size(), cap, &err)) {
        return jsonError(400, "INVALID_IMAGE", err);
    }
    // Only remember IDs that actually stored an image so a rejected upload can be retried.
    rememberRequestId(req_id);

    if (actions_.mark_capture_uploaded) {
        actions_.mark_capture_uploaded(req_id);
    }

    EventRecord evt;
    evt.ts = ts;
    evt.drawer_id = drawer_id;
    evt.type = "camera_captured";
    evt.source = "camera";
    evt.detail = "Captured image " + cap.id + " (" + std::to_string(cap.size_bytes) + " B, trigger=" + trigger + ")";
    storage_.appendEvent(evt);

    RecognitionRecord rec;
    if (actions_.run_recognition) {
        actions_.run_recognition(cap, rec);
    } else {
        rec.id = "rec-" + cap.id;
        rec.capture_id = cap.id;
        rec.drawer_id = drawer_id;
        rec.status = "needs_verification";
        rec.predicted_category = "Unknown";
        rec.confidence = 0.0f;
        rec.engine = "none";
        rec.external_cv_available = false;
        rec.verified_by_user = false;
        rec.ts = ts;
        storage_.appendRecognition(rec);
    }

    if (actions_.broadcast_ws) {
        actions_.broadcast_ws("capture_ready", "{\"capture_id\":\"" + json::escape(cap.id) + "\"}");
    }

    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("capture_id", cap.id);
    jb.keyValue("size_bytes", cap.size_bytes);
    jb.keyValue("recognition_id", rec.id);
    jb.endObject();
    return jsonOk(jb.take(), 201);
}

HttpResponse ApiRouter::handleCameraLatest() {
    const auto* latest = storage_.latestCapture();
    if (!latest) return jsonError(404, "NOT_FOUND", "No image captured yet");
    return handleCameraCaptureById(latest->id);
}

HttpResponse ApiRouter::handleCameraCaptureById(const std::string& id) {
    HttpResponse resp;
    if (!storage_.readCaptureImage(id, resp.binary_body)) {
        return jsonError(404, "NOT_FOUND", "Capture image not found");
    }
    resp.status = 200;
    resp.content_type = "image/jpeg";
    resp.is_binary = true;
    return resp;
}

HttpResponse ApiRouter::handleRecognitionHistory() {
    json::Builder jb(1024);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.key("history");
    jb.beginArray();
    const auto& hist = storage_.recognitions();
    for (auto it = hist.rbegin(); it != hist.rend(); ++it) {
        jb.beginObject();
        jb.keyValue("id", it->id);
        jb.keyValue("capture_id", it->capture_id);
        jb.keyValue("drawer_id", it->drawer_id);
        jb.keyValue("status", it->status);
        jb.keyValue("predicted_category", it->predicted_category);
        if (it->predicted_item_id.empty()) jb.keyNull("predicted_item_id");
        else jb.keyValue("predicted_item_id", it->predicted_item_id);
        jb.keyValue("confidence", static_cast<double>(it->confidence), 2);
        jb.keyValue("engine", it->engine);
        jb.keyValue("external_cv_available", it->external_cv_available);
        jb.keyValue("verified_by_user", it->verified_by_user);
        jb.keyValue("ts", it->ts);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleRecognitionVerify(const std::string& id, const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    auto* rec = storage_.findRecognition(id);
    if (!rec) return jsonError(404, "NOT_FOUND", "Recognition record not found");

    json::Value body;
    std::string perr;
    if (!json::parse(req.body, body, &perr) || !body.isObject()) {
        return jsonError(400, "INVALID_JSON", perr);
    }

    rec->verified_by_user = true;
    rec->status = "verified";
    rec->confidence = 1.0f;
    if (body.has("category")) rec->predicted_category = body.getString("category", rec->predicted_category);
    if (body.has("item_id")) rec->predicted_item_id = body.getString("item_id", rec->predicted_item_id);
    storage_.saveRecognitions();

    EventRecord evt;
    evt.ts = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    evt.drawer_id = rec->drawer_id;
    evt.type = "recognition_verified";
    evt.source = "user";
    evt.item_id = rec->predicted_item_id;
    evt.detail = "User verified recognition " + rec->id + " as " + rec->predicted_category;
    storage_.appendEvent(evt);
    return jsonOk("{\"ok\":true}");
}

HttpResponse ApiRouter::handleEvents(const HttpRequest& req) {
    std::string filter_type = req.queryParam("type");
    int64_t from_ts = std::atoll(req.queryParam("from", "0").c_str());
    int64_t to_ts = std::atoll(req.queryParam("to", "0").c_str());

    json::Builder jb(1536);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.key("events");
    jb.beginArray();
    const auto& evts = storage_.events();
    for (auto it = evts.rbegin(); it != evts.rend(); ++it) {
        if (!filter_type.empty() && it->type != filter_type) continue;
        if (from_ts > 0 && static_cast<int64_t>(it->ts) < from_ts) continue;
        if (to_ts > 0 && static_cast<int64_t>(it->ts) > to_ts) continue;

        jb.beginObject();
        jb.keyValue("id", it->id);
        jb.keyValue("ts", it->ts);
        jb.keyValue("drawer_id", it->drawer_id);
        jb.keyValue("type", it->type);
        jb.keyValue("source", it->source);
        jb.keyValue("detail", it->detail);
        if (it->item_id.empty()) jb.keyNull("item_id");
        else jb.keyValue("item_id", it->item_id);
        jb.keyValue("delta_g", static_cast<double>(it->delta_g), 2);
        jb.keyValue("delta_qty", static_cast<int>(it->delta_qty));
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleSettingsGet() {
    json::Builder jb(1280);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.rawKeyValue("settings", cfg_.toSafeJson());
    jb.endObject();
    return jsonOk(jb.take());
}

HttpResponse ApiRouter::handleSettingsPut(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    std::string err;
    bool wifi_changed = false;
    if (!cfg_.applySettingsPatchJson(req.body, err, wifi_changed)) {
        return jsonError(400, "VALIDATION_ERROR", err);
    }
    if (wifi_changed && actions_.on_wifi_config_changed) {
        actions_.on_wifi_config_changed();
    }
    return handleSettingsGet();
}

HttpResponse ApiRouter::handleBackup() {
    uint64_t ts = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    return jsonOk(storage_.exportBackupJson(ts));
}

HttpResponse ApiRouter::handleRestore(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    std::string err;
    if (!storage_.importRestoreJson(req.body, err)) {
        return jsonError(400, "RESTORE_FAILED", err);
    }
    EventRecord evt;
    evt.ts = actions_.unix_or_uptime_s ? actions_.unix_or_uptime_s() : 0ULL;
    evt.drawer_id = DEFAULT_DRAWER_ID;
    evt.type = "backup_restored";
    evt.source = "user";
    evt.detail = "Restored configuration/inventory snapshot";
    storage_.appendEvent(evt);
    return jsonOk("{\"ok\":true}");
}

HttpResponse ApiRouter::handleSimState(const HttpRequest& req) {
    HttpResponse auth_err;
    if (!authorizeDashboard(req, auth_err)) return auth_err;

    if (!DARGY_ALLOW_SIMULATION || !cfg_.config().sensor.simulation_mode) {
        return jsonError(403, "SIMULATION_DISABLED", "Enable sensor.simulation_mode first before injecting simulated hardware states");
    }
    std::string err;
    if (!actions_.apply_sim_state || !actions_.apply_sim_state(req.body, err)) {
        return jsonError(400, "SIM_ERROR", err.empty() ? "Invalid simulation payload" : err);
    }
    return jsonOk("{\"ok\":true,\"source\":\"simulated\"}");
}

}  // namespace dargy
