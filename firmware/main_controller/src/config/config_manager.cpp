#include "config_manager.h"

#include "../utils/crypto_util.h"
#include "../utils/math_util.h"
#include "../utils/mini_json.h"

#include <algorithm>
#include <cstdio>
#include <random>

namespace dargy {

namespace {
std::string makeKey(const std::string& ns, const std::string& key) {
    return ns + "::" + key;
}

constexpr const char* SETTINGS_PATH = "/config/settings.json";
}  // namespace

bool MemoryKeyValueStore::putString(const std::string& ns, const std::string& key, const std::string& value) {
    strings_[makeKey(ns, key)] = value;
    return true;
}

std::string MemoryKeyValueStore::getString(const std::string& ns, const std::string& key, const std::string& fallback) {
    auto it = strings_.find(makeKey(ns, key));
    return it == strings_.end() ? fallback : it->second;
}

bool MemoryKeyValueStore::putFloat(const std::string& ns, const std::string& key, float value) {
    floats_[makeKey(ns, key)] = value;
    return true;
}

float MemoryKeyValueStore::getFloat(const std::string& ns, const std::string& key, float fallback) {
    auto it = floats_.find(makeKey(ns, key));
    return it == floats_.end() ? fallback : it->second;
}

bool MemoryKeyValueStore::putInt32(const std::string& ns, const std::string& key, int32_t value) {
    ints_[makeKey(ns, key)] = value;
    return true;
}

int32_t MemoryKeyValueStore::getInt32(const std::string& ns, const std::string& key, int32_t fallback) {
    auto it = ints_.find(makeKey(ns, key));
    return it == ints_.end() ? fallback : it->second;
}

bool MemoryKeyValueStore::putUInt64(const std::string& ns, const std::string& key, uint64_t value) {
    u64s_[makeKey(ns, key)] = value;
    return true;
}

uint64_t MemoryKeyValueStore::getUInt64(const std::string& ns, const std::string& key, uint64_t fallback) {
    auto it = u64s_.find(makeKey(ns, key));
    return it == u64s_.end() ? fallback : it->second;
}

bool MemoryKeyValueStore::putBool(const std::string& ns, const std::string& key, bool value) {
    bools_[makeKey(ns, key)] = value;
    return true;
}

bool MemoryKeyValueStore::getBool(const std::string& ns, const std::string& key, bool fallback) {
    auto it = bools_.find(makeKey(ns, key));
    return it == bools_.end() ? fallback : it->second;
}

ConfigManager::ConfigManager(IKeyValueStore& kv, IFileStore& fs) : kv_(kv), fs_(fs) {}

void ConfigManager::ensureProvisionedCamToken() {
    if (!cfg_.auth.cam_token.empty()) return;
    // Generate a 24-hex-char device token on first boot instead of hardcoding secrets.
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<unsigned int> dist(0, 255);
    char buf[25];
    for (int i = 0; i < 12; ++i) {
        std::snprintf(buf + i * 2, 3, "%02x", dist(gen));
    }
    buf[24] = '\0';
    cfg_.auth.cam_token = buf;
    saveAuthToNvs();
}

bool ConfigManager::load() {
    // 1. Load NVS networking credentials & mode
    cfg_.network.mode = wifiModeFromString(kv_.getString("sb_net", "mode", "ap_sta"));
    cfg_.network.sta_ssid = kv_.getString("sb_net", "sta_ssid", "");
    cfg_.network.sta_pass = kv_.getString("sb_net", "sta_pass", "");
    cfg_.network.use_static_ip = kv_.getBool("sb_net", "use_static", true);
    cfg_.network.static_ip = kv_.getString("sb_net", "static_ip", "172.16.147.12");
    cfg_.network.gateway = kv_.getString("sb_net", "gateway", "172.16.147.1");
    cfg_.network.subnet = kv_.getString("sb_net", "subnet", "255.255.255.0");
    cfg_.network.ap_ssid = kv_.getString("sb_net", "ap_ssid", "Dargy-AP");
    cfg_.network.ap_pass = kv_.getString("sb_net", "ap_pass", "");
    cfg_.network.mdns_host = kv_.getString("sb_net", "mdns", "dargy");

    // 2. Load NVS auth & camera provisioning
    cfg_.auth.dashboard_auth_enabled = kv_.getBool("sb_auth", "enabled", false);
    cfg_.auth.admin_token_hash = kv_.getString("sb_auth", "pin_hash", "");
    cfg_.auth.cam_device_id = kv_.getString("sb_auth", "cam_id", "dargy-cam-1");
    cfg_.auth.cam_token = kv_.getString("sb_auth", "cam_token", "");
    ensureProvisionedCamToken();

    // 3. Load NVS calibration
    cfg_.sensor.calibration_factor = kv_.getFloat("sb_cal", "d1_factor", 420.0f);
    if (cfg_.sensor.calibration_factor <= 0.001f) cfg_.sensor.calibration_factor = 420.0f;
    cfg_.sensor.tare_offset = kv_.getInt32("sb_cal", "d1_tare", 0);
    cfg_.sensor.calibrated = kv_.getBool("sb_cal", "d1_valid", false);
    cfg_.sensor.calibration_ts = kv_.getUInt64("sb_cal", "d1_ts", 0);

    // 4. Load LittleFS settings JSON if present
    std::string raw;
    if (fs_.exists(SETTINGS_PATH) && fs_.readText(SETTINGS_PATH, raw)) {
        json::Value root;
        if (json::parse(raw, root) && root.isObject()) {
            cfg_.device_name = root.getString("device_name", cfg_.device_name);

            if (const auto* s = root.get("sensor")) {
                cfg_.sensor.ema_alpha = static_cast<float>(clampVal(s->getDouble("ema_alpha", cfg_.sensor.ema_alpha), 0.05, 1.0));
                cfg_.sensor.stability_band_g = static_cast<float>(clampVal(s->getDouble("stability_band_g", cfg_.sensor.stability_band_g), 0.05, 50.0));
                cfg_.sensor.stability_samples = static_cast<uint8_t>(clampVal<int64_t>(s->getInt("stability_samples", cfg_.sensor.stability_samples), 3, 24));
                cfg_.sensor.deadband_g = static_cast<float>(clampVal(s->getDouble("deadband_g", cfg_.sensor.deadband_g), 0.05, 20.0));
                cfg_.sensor.reed_open_high = s->getBool("reed_open_high", cfg_.sensor.reed_open_high);
                cfg_.sensor.simulation_mode = s->getBool("simulation_mode", cfg_.sensor.simulation_mode);
            }
            if (const auto* l = root.get("lighting")) {
                cfg_.lighting.auto_on_open = l->getBool("auto_on_open", cfg_.lighting.auto_on_open);
                cfg_.lighting.default_brightness = static_cast<uint8_t>(clampVal<int64_t>(l->getInt("default_brightness", cfg_.lighting.default_brightness), 0, 100));
                cfg_.lighting.timeout_s = static_cast<uint16_t>(clampVal<int64_t>(l->getInt("timeout_s", cfg_.lighting.timeout_s), 5, 3600));
            }
            if (const auto* c = root.get("camera")) {
                cfg_.camera.capture_on_open = c->getBool("capture_on_open", cfg_.camera.capture_on_open);
                cfg_.camera.capture_on_close = c->getBool("capture_on_close", cfg_.camera.capture_on_close);
                cfg_.camera.settle_delay_ms = static_cast<uint16_t>(clampVal<int64_t>(c->getInt("settle_delay_ms", cfg_.camera.settle_delay_ms), 100, 5000));
                cfg_.camera.jpeg_quality = static_cast<uint8_t>(clampVal<int64_t>(c->getInt("jpeg_quality", cfg_.camera.jpeg_quality), 10, 45));
                cfg_.camera.frame_size = c->getString("frame_size", cfg_.camera.frame_size);
                cfg_.camera.external_cv_enabled = c->getBool("external_cv_enabled", cfg_.camera.external_cv_enabled);
                cfg_.camera.external_cv_url = c->getString("external_cv_url", cfg_.camera.external_cv_url);
            }
        }
    } else {
        saveSettingsJson();
    }
    return true;
}

bool ConfigManager::saveNetworkToNvs() {
    bool ok = true;
    ok &= kv_.putString("sb_net", "mode", wifiModeToString(cfg_.network.mode));
    ok &= kv_.putString("sb_net", "sta_ssid", cfg_.network.sta_ssid);
    ok &= kv_.putString("sb_net", "sta_pass", cfg_.network.sta_pass);
    ok &= kv_.putBool("sb_net", "use_static", cfg_.network.use_static_ip);
    ok &= kv_.putString("sb_net", "static_ip", cfg_.network.static_ip);
    ok &= kv_.putString("sb_net", "gateway", cfg_.network.gateway);
    ok &= kv_.putString("sb_net", "subnet", cfg_.network.subnet);
    ok &= kv_.putString("sb_net", "ap_ssid", cfg_.network.ap_ssid);
    ok &= kv_.putString("sb_net", "ap_pass", cfg_.network.ap_pass);
    ok &= kv_.putString("sb_net", "mdns", cfg_.network.mdns_host);
    return ok;
}

bool ConfigManager::saveCalibrationToNvs() {
    bool ok = true;
    ok &= kv_.putFloat("sb_cal", "d1_factor", cfg_.sensor.calibration_factor);
    ok &= kv_.putInt32("sb_cal", "d1_tare", cfg_.sensor.tare_offset);
    ok &= kv_.putBool("sb_cal", "d1_valid", cfg_.sensor.calibrated);
    ok &= kv_.putUInt64("sb_cal", "d1_ts", cfg_.sensor.calibration_ts);
    return ok;
}

bool ConfigManager::saveAuthToNvs() {
    bool ok = true;
    ok &= kv_.putBool("sb_auth", "enabled", cfg_.auth.dashboard_auth_enabled);
    ok &= kv_.putString("sb_auth", "pin_hash", cfg_.auth.admin_token_hash);
    ok &= kv_.putString("sb_auth", "cam_id", cfg_.auth.cam_device_id);
    ok &= kv_.putString("sb_auth", "cam_token", cfg_.auth.cam_token);
    return ok;
}

bool ConfigManager::saveSettingsJson() {
    fs_.ensureDir("/config");
    json::Builder jb(768);
    jb.beginObject();
    jb.keyValue("device_name", cfg_.device_name);

    jb.key("sensor");
    jb.beginObject();
    jb.keyValue("ema_alpha", static_cast<double>(cfg_.sensor.ema_alpha), 3);
    jb.keyValue("stability_band_g", static_cast<double>(cfg_.sensor.stability_band_g), 2);
    jb.keyValue("stability_samples", static_cast<int>(cfg_.sensor.stability_samples));
    jb.keyValue("deadband_g", static_cast<double>(cfg_.sensor.deadband_g), 2);
    jb.keyValue("reed_open_high", cfg_.sensor.reed_open_high);
    jb.keyValue("simulation_mode", cfg_.sensor.simulation_mode);
    jb.endObject();

    jb.key("lighting");
    jb.beginObject();
    jb.keyValue("auto_on_open", cfg_.lighting.auto_on_open);
    jb.keyValue("default_brightness", static_cast<int>(cfg_.lighting.default_brightness));
    jb.keyValue("timeout_s", static_cast<int>(cfg_.lighting.timeout_s));
    jb.endObject();

    jb.key("camera");
    jb.beginObject();
    jb.keyValue("capture_on_open", cfg_.camera.capture_on_open);
    jb.keyValue("capture_on_close", cfg_.camera.capture_on_close);
    jb.keyValue("settle_delay_ms", static_cast<int>(cfg_.camera.settle_delay_ms));
    jb.keyValue("jpeg_quality", static_cast<int>(cfg_.camera.jpeg_quality));
    jb.keyValue("frame_size", cfg_.camera.frame_size);
    jb.keyValue("external_cv_enabled", cfg_.camera.external_cv_enabled);
    jb.keyValue("external_cv_url", cfg_.camera.external_cv_url);
    jb.endObject();

    jb.endObject();
    return fs_.writeTextAtomic(SETTINGS_PATH, jb.str());
}

std::string ConfigManager::toSafeJson() const {
    json::Builder jb(1024);
    jb.beginObject();
    jb.keyValue("device_name", cfg_.device_name);

    jb.key("network");
    jb.beginObject();
    jb.keyValue("mode", wifiModeToString(cfg_.network.mode));
    jb.keyValue("sta_ssid", cfg_.network.sta_ssid);
    jb.keyValue("sta_password_configured", !cfg_.network.sta_pass.empty());
    jb.keyValue("use_static_ip", cfg_.network.use_static_ip);
    jb.keyValue("static_ip", cfg_.network.static_ip);
    jb.keyValue("gateway", cfg_.network.gateway);
    jb.keyValue("subnet", cfg_.network.subnet);
    jb.keyValue("ap_ssid", cfg_.network.ap_ssid);
    jb.keyValue("ap_password_configured", !cfg_.network.ap_pass.empty());
    jb.keyValue("mdns_host", cfg_.network.mdns_host);
    jb.endObject();

    jb.key("auth");
    jb.beginObject();
    jb.keyValue("dashboard_auth_enabled", cfg_.auth.dashboard_auth_enabled);
    jb.keyValue("pin_configured", !cfg_.auth.admin_token_hash.empty());
    jb.keyValue("cam_device_id", cfg_.auth.cam_device_id);
    jb.keyValue("cam_token_configured", !cfg_.auth.cam_token.empty());
    jb.endObject();

    jb.key("calibration");
    jb.beginObject();
    jb.keyValue("calibrated", cfg_.sensor.calibrated);
    jb.keyValue("calibration_factor", static_cast<double>(cfg_.sensor.calibration_factor), 3);
    jb.keyValue("tare_offset", static_cast<int64_t>(cfg_.sensor.tare_offset));
    jb.keyValue("calibration_ts", cfg_.sensor.calibration_ts);
    jb.endObject();

    jb.key("sensor");
    jb.beginObject();
    jb.keyValue("ema_alpha", static_cast<double>(cfg_.sensor.ema_alpha), 3);
    jb.keyValue("stability_band_g", static_cast<double>(cfg_.sensor.stability_band_g), 2);
    jb.keyValue("stability_samples", static_cast<int>(cfg_.sensor.stability_samples));
    jb.keyValue("deadband_g", static_cast<double>(cfg_.sensor.deadband_g), 2);
    jb.keyValue("reed_open_high", cfg_.sensor.reed_open_high);
    jb.keyValue("simulation_mode", cfg_.sensor.simulation_mode);
    jb.endObject();

    jb.key("lighting");
    jb.beginObject();
    jb.keyValue("auto_on_open", cfg_.lighting.auto_on_open);
    jb.keyValue("default_brightness", static_cast<int>(cfg_.lighting.default_brightness));
    jb.keyValue("timeout_s", static_cast<int>(cfg_.lighting.timeout_s));
    jb.endObject();

    jb.key("camera");
    jb.beginObject();
    jb.keyValue("capture_on_open", cfg_.camera.capture_on_open);
    jb.keyValue("capture_on_close", cfg_.camera.capture_on_close);
    jb.keyValue("settle_delay_ms", static_cast<int>(cfg_.camera.settle_delay_ms));
    jb.keyValue("jpeg_quality", static_cast<int>(cfg_.camera.jpeg_quality));
    jb.keyValue("frame_size", cfg_.camera.frame_size);
    jb.keyValue("external_cv_enabled", cfg_.camera.external_cv_enabled);
    jb.keyValue("external_cv_url", cfg_.camera.external_cv_url);
    jb.endObject();

    jb.endObject();
    return jb.take();
}

bool ConfigManager::applySettingsPatchJson(const std::string& body, std::string& error_msg, bool& wifi_changed) {
    wifi_changed = false;
    json::Value root;
    if (!json::parse(body, root, &error_msg) || !root.isObject()) {
        if (error_msg.empty()) error_msg = "Expected JSON object";
        return false;
    }

    if (root.has("device_name")) {
        std::string name = root.getString("device_name");
        if (name.empty() || name.size() > 32) {
            error_msg = "device_name must be 1..32 chars";
            return false;
        }
        cfg_.device_name = name;
    }

    if (const auto* n = root.get("network")) {
        if (!n->isObject()) { error_msg = "network must be an object"; return false; }
        if (n->has("mode")) {
            std::string m = n->getString("mode");
            if (m != "sta" && m != "ap" && m != "ap_sta") {
                error_msg = "network.mode must be sta, ap, or ap_sta";
                return false;
            }
            cfg_.network.mode = wifiModeFromString(m);
            wifi_changed = true;
        }
        if (n->has("sta_ssid")) {
            std::string ssid = n->getString("sta_ssid");
            if (ssid.size() > 32) { error_msg = "sta_ssid max length 32"; return false; }
            cfg_.network.sta_ssid = ssid;
            wifi_changed = true;
        }
        if (n->has("sta_pass")) {
            std::string pass = n->getString("sta_pass");
            if (!pass.empty() && (pass.size() < 8 || pass.size() > 63)) {
                error_msg = "sta_pass must be empty or 8..63 chars";
                return false;
            }
            cfg_.network.sta_pass = pass;
            wifi_changed = true;
        }
        if (n->has("ap_ssid")) {
            std::string ap = n->getString("ap_ssid");
            if (ap.empty() || ap.size() > 32) { error_msg = "ap_ssid must be 1..32 chars"; return false; }
            cfg_.network.ap_ssid = ap;
            wifi_changed = true;
        }
        if (n->has("ap_pass")) {
            std::string app = n->getString("ap_pass");
            if (!app.empty() && (app.size() < 8 || app.size() > 63)) {
                error_msg = "ap_pass must be empty or 8..63 chars";
                return false;
            }
            cfg_.network.ap_pass = app;
            wifi_changed = true;
        }
        if (n->has("mdns_host")) {
            std::string mdns = n->getString("mdns_host");
            if (mdns.empty() || mdns.size() > 32) { error_msg = "mdns_host must be 1..32 chars"; return false; }
            cfg_.network.mdns_host = mdns;
            wifi_changed = true;
        }
        if (n->has("use_static_ip")) {
            cfg_.network.use_static_ip = n->getBool("use_static_ip", cfg_.network.use_static_ip);
            wifi_changed = true;
        }
        if (n->has("static_ip")) {
            cfg_.network.static_ip = n->getString("static_ip", cfg_.network.static_ip);
            wifi_changed = true;
        }
        if (n->has("gateway")) {
            cfg_.network.gateway = n->getString("gateway", cfg_.network.gateway);
            wifi_changed = true;
        }
        if (n->has("subnet")) {
            cfg_.network.subnet = n->getString("subnet", cfg_.network.subnet);
            wifi_changed = true;
        }
    }

    if (const auto* s = root.get("sensor")) {
        if (!s->isObject()) { error_msg = "sensor must be an object"; return false; }
        if (s->has("ema_alpha")) {
            double a = s->getDouble("ema_alpha", -1.0);
            if (a < 0.05 || a > 1.0) { error_msg = "ema_alpha must be 0.05..1.0"; return false; }
            cfg_.sensor.ema_alpha = static_cast<float>(a);
        }
        if (s->has("stability_band_g")) {
            double b = s->getDouble("stability_band_g", -1.0);
            if (b < 0.05 || b > 50.0) { error_msg = "stability_band_g must be 0.05..50.0"; return false; }
            cfg_.sensor.stability_band_g = static_cast<float>(b);
        }
        if (s->has("stability_samples")) {
            int64_t n = s->getInt("stability_samples", -1);
            if (n < 3 || n > 24) { error_msg = "stability_samples must be 3..24"; return false; }
            cfg_.sensor.stability_samples = static_cast<uint8_t>(n);
        }
        if (s->has("deadband_g")) {
            double d = s->getDouble("deadband_g", -1.0);
            if (d < 0.05 || d > 20.0) { error_msg = "deadband_g must be 0.05..20.0"; return false; }
            cfg_.sensor.deadband_g = static_cast<float>(d);
        }
        if (s->has("reed_open_high")) cfg_.sensor.reed_open_high = s->getBool("reed_open_high", true);
        if (s->has("simulation_mode")) cfg_.sensor.simulation_mode = s->getBool("simulation_mode", false);
    }

    if (const auto* l = root.get("lighting")) {
        if (!l->isObject()) { error_msg = "lighting must be an object"; return false; }
        if (l->has("auto_on_open")) cfg_.lighting.auto_on_open = l->getBool("auto_on_open", true);
        if (l->has("default_brightness")) {
            int64_t br = l->getInt("default_brightness", -1);
            if (br < 0 || br > 100) { error_msg = "default_brightness must be 0..100"; return false; }
            cfg_.lighting.default_brightness = static_cast<uint8_t>(br);
        }
        if (l->has("timeout_s")) {
            int64_t t = l->getInt("timeout_s", -1);
            if (t < 5 || t > 3600) { error_msg = "timeout_s must be 5..3600"; return false; }
            cfg_.lighting.timeout_s = static_cast<uint16_t>(t);
        }
    }

    if (const auto* c = root.get("camera")) {
        if (!c->isObject()) { error_msg = "camera must be an object"; return false; }
        if (c->has("capture_on_open")) cfg_.camera.capture_on_open = c->getBool("capture_on_open", true);
        if (c->has("capture_on_close")) cfg_.camera.capture_on_close = c->getBool("capture_on_close", true);
        if (c->has("settle_delay_ms")) {
            int64_t d = c->getInt("settle_delay_ms", -1);
            if (d < 100 || d > 5000) { error_msg = "settle_delay_ms must be 100..5000"; return false; }
            cfg_.camera.settle_delay_ms = static_cast<uint16_t>(d);
        }
        if (c->has("jpeg_quality")) {
            int64_t q = c->getInt("jpeg_quality", -1);
            if (q < 10 || q > 45) { error_msg = "jpeg_quality must be 10..45"; return false; }
            cfg_.camera.jpeg_quality = static_cast<uint8_t>(q);
        }
        if (c->has("frame_size")) {
            std::string fs = c->getString("frame_size");
            if (fs != "VGA" && fs != "SVGA" && fs != "QVGA") {
                error_msg = "frame_size must be QVGA, VGA, or SVGA";
                return false;
            }
            cfg_.camera.frame_size = fs;
        }
        if (c->has("external_cv_enabled")) cfg_.camera.external_cv_enabled = c->getBool("external_cv_enabled", false);
        if (c->has("external_cv_url")) cfg_.camera.external_cv_url = c->getString("external_cv_url");
    }

    if (const auto* a = root.get("auth")) {
        if (!a->isObject()) { error_msg = "auth must be an object"; return false; }
        if (a->has("dashboard_pin")) {
            std::string pin = a->getString("dashboard_pin");
            if (!pin.empty() && pin.size() < 4) {
                error_msg = "dashboard_pin must be at least 4 chars or empty to disable";
                return false;
            }
            setDashboardPin(pin);
        }
        if (a->has("cam_device_id")) {
            std::string id = a->getString("cam_device_id");
            if (!id.empty() && id.size() <= 32) cfg_.auth.cam_device_id = id;
        }
        if (a->has("cam_token")) {
            std::string tok = a->getString("cam_token");
            if (tok.size() >= 8 && tok.size() <= 64) {
                cfg_.auth.cam_token = tok;
            } else if (!tok.empty()) {
                error_msg = "cam_token must be 8..64 chars";
                return false;
            }
        }
        saveAuthToNvs();
    }

    if (wifi_changed) saveNetworkToNvs();
    saveSettingsJson();
    return true;
}

void ConfigManager::setDashboardPin(const std::string& raw_pin_or_empty) {
    if (raw_pin_or_empty.empty()) {
        cfg_.auth.dashboard_auth_enabled = false;
        cfg_.auth.admin_token_hash.clear();
    } else {
        cfg_.auth.dashboard_auth_enabled = true;
        cfg_.auth.admin_token_hash = crypto::sha256Hex("dargy:" + raw_pin_or_empty);
    }
}

bool ConfigManager::verifyDashboardToken(const std::string& raw_token) const {
    if (!cfg_.auth.dashboard_auth_enabled || cfg_.auth.admin_token_hash.empty()) {
        return true;
    }
    if (raw_token.empty()) return false;
    return crypto::constantTimeEqual(crypto::sha256Hex("dargy:" + raw_token), cfg_.auth.admin_token_hash);
}

bool ConfigManager::verifyCameraCredentials(const std::string& device_id, const std::string& raw_token) const {
    if (device_id.empty() || raw_token.empty()) return false;
    return crypto::constantTimeEqual(device_id, cfg_.auth.cam_device_id) &&
           crypto::constantTimeEqual(raw_token, cfg_.auth.cam_token);
}

}  // namespace dargy
