#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

#include "src/api/api_router.h"
#include "src/config/board_config.h"
#include "src/config/config_manager.h"
#include "src/diagnostics/diagnostics_manager.h"
#include "src/display/st7789_display.h"
#include "src/inventory/inventory_engine.h"
#include "src/networking/wifi_manager.h"
#include "src/sensors/lighting_controller.h"
#include "src/sensors/sensor_manager.h"
#include "src/sensors/sim_sensors.h"
#include "src/storage/esp_storage.h"
#include "src/storage/storage_manager.h"
#include "src/utils/mini_json.h"
#include "src/webserver/web_server_manager.h"
#include "src/webserver/ws_hub.h"

using namespace dargy;

namespace {

EspKeyValueStore g_kv;
EspLittleFsStore g_fs;
ConfigManager g_cfg(g_kv, g_fs);
StorageManager g_storage(g_fs, g_cfg);
InventoryEngine g_inventory(g_cfg, g_storage);
DrawerWorkflowFsm g_workflow(g_cfg, g_storage, g_inventory);
WiFiManager g_wifi(g_cfg);
WsHub g_ws(81);

SensorManager g_sensors(g_cfg, pins::HX711_DOUT, pins::HX711_SCK, pins::REED_DOOR);
LightingController g_lighting(pins::LED_MOSFET_1, pins::LED_MOSFET_2);
St7789Display g_display(pins::TFT_SCK, pins::TFT_MOSI, pins::TFT_CS, pins::TFT_DC, pins::TFT_RST, pins::TFT_BLK);
SimSensorController g_sim(g_cfg);

CameraDeviceState g_cam_state;
uint32_t g_req_seq = 1;
uint32_t g_min_heap = UINT32_MAX;
uint32_t g_last_ws_push_ms = 0;
bool g_sim_prev_door_open = false;
bool g_external_cv_available = false;
String g_serial_line;

ApiRouter* g_router = nullptr;
WebServerManager* g_web = nullptr;

const char* resetReasonString(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON: return "power_on";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_BROWNOUT: return "brownout";
        default: return "other";
    }
}

SensorSnapshot activeSnapshot() {
    if (DARGY_ALLOW_SIMULATION && g_cfg.config().sensor.simulation_mode) {
        SensorSnapshot s = g_sim.snapshot();
        s.led_on = g_lighting.isOn();
        s.led_brightness = g_lighting.brightness();
        return s;
    }
    return g_sensors.getSnapshot();
}

bool queueCameraCapture(const std::string& trigger, std::string& out_req_id, std::string& out_err) {
    if (!g_cam_state.registered || (millis() - g_cam_state.last_seen_ms) > 35000ULL) {
        out_err = "ESP32-CAM is offline";
        return false;
    }
    char buf[24];
    std::snprintf(buf, sizeof(buf), "req-%lu", static_cast<unsigned long>(g_req_seq++));
    out_req_id = buf;
    g_cam_state.capture_pending = true;
    g_cam_state.pending_request_id = out_req_id;
    g_cam_state.pending_trigger = trigger;

    // Best-effort direct trigger to ESP32-CAM HTTP endpoint; falls back cleanly to telemetry poll reply.
    if (!g_cam_state.ip_address.empty() && WiFi.status() == WL_CONNECTED) {
        HTTPClient http;
        http.setTimeout(1200);
        String url = String("http://") + g_cam_state.ip_address.c_str() +
                     "/capture?request_id=" + out_req_id.c_str() +
                     "&trigger=" + trigger.c_str();
        http.begin(url);
        int code = http.POST("");
        http.end();
        if (code == 200) {
            g_cam_state.capture_pending = false;
        }
    }
    return true;
}

bool callExternalCvService(const CaptureRecord& cap,
                           std::string& out_cat,
                           std::string& out_item_id,
                           float& out_conf,
                           std::string& out_err) {
    const auto& url = g_cfg.config().camera.external_cv_url;
    if (url.empty() || WiFi.status() != WL_CONNECTED) {
        g_external_cv_available = false;
        out_err = "External CV unreachable";
        return false;
    }
    std::vector<uint8_t> jpeg;
    if (!g_storage.readCaptureImage(cap.id, jpeg)) {
        out_err = "Capture file unavailable";
        return false;
    }
    HTTPClient http;
    http.setTimeout(2500);
    http.begin(url.c_str());
    http.addHeader("Content-Type", "image/jpeg");
    http.addHeader("X-Drawer-ID", cap.drawer_id.c_str());
    http.addHeader("X-Capture-ID", cap.id.c_str());
    int code = http.POST(jpeg.data(), jpeg.size());
    String body = (code == 200) ? http.getString() : "";
    http.end();

    if (code != 200) {
        g_external_cv_available = false;
        out_err = "External CV HTTP error";
        return false;
    }
    json::Value parsed;
    if (!json::parse(std::string(body.c_str()), parsed) || !parsed.isObject()) {
        g_external_cv_available = false;
        out_err = "Invalid JSON from external CV";
        return false;
    }
    g_external_cv_available = true;
    out_cat = parsed.getString("category", "Unknown");
    out_item_id = parsed.getString("item_id", "");
    out_conf = static_cast<float>(parsed.getDouble("confidence", 0.0));
    return true;
}

void processSerialLine(const String& line) {
    String cmd = line;
    cmd.trim();
    if (cmd.isEmpty()) return;

    if (cmd.equalsIgnoreCase("STATUS")) {
        SensorSnapshot s = activeSnapshot();
        Serial.printf("[Dargy] FW=%s Mode=%s IP=%s Heap=%lu Sim=%d Weight=%.2fg Door=%s Health=%s CamOnline=%d\n",
                      FIRMWARE_VERSION,
                      g_wifi.modeString().c_str(),
                      g_wifi.activeIp().c_str(),
                      static_cast<unsigned long>(ESP.getFreeHeap()),
                      g_cfg.config().sensor.simulation_mode ? 1 : 0,
                      s.weight_g,
                      s.drawer_open ? "OPEN" : "CLOSED",
                      sensorHealthToString(s.health),
                      g_cam_state.online ? 1 : 0);
        Serial.printf("[Dargy] CamID=%s CamToken=%s\n",
                      g_cfg.config().auth.cam_device_id.c_str(),
                      g_cfg.config().auth.cam_token.c_str());
        return;
    }
    if (cmd.startsWith("SET_WIFI ")) {
        int sp = cmd.indexOf(' ', 9);
        if (sp <= 9) {
            Serial.println("[Dargy] Usage: SET_WIFI <ssid> <password>");
            return;
        }
        String ssid = cmd.substring(9, sp);
        String pass = cmd.substring(sp + 1);
        g_cfg.config().network.sta_ssid = ssid.c_str();
        g_cfg.config().network.sta_pass = pass.c_str();
        g_cfg.config().network.mode = WifiMode::AP_STA;
        g_cfg.saveNetworkToNvs();
        g_wifi.reconfigure();
        Serial.printf("[Dargy] Saved STA SSID='%s', reconfiguring Wi-Fi\n", ssid.c_str());
        return;
    }
    if (cmd.equalsIgnoreCase("SIM_ON")) {
        g_cfg.config().sensor.simulation_mode = true;
        g_cfg.saveSettingsJson();
        Serial.println("[Dargy] Simulation mode ENABLED");
        return;
    }
    if (cmd.equalsIgnoreCase("SIM_OFF")) {
        g_cfg.config().sensor.simulation_mode = false;
        g_cfg.saveSettingsJson();
        Serial.println("[Dargy] Simulation mode DISABLED");
        return;
    }
    if (cmd.equalsIgnoreCase("RESET_AUTH")) {
        g_cfg.setDashboardPin("");
        g_cfg.saveAuthToNvs();
        Serial.println("[Dargy] Dashboard PIN auth cleared");
        return;
    }
    if (cmd.startsWith("SET_IP ")) {
        int p1 = cmd.indexOf(' ', 7);
        int p2 = p1 > 0 ? cmd.indexOf(' ', p1 + 1) : -1;
        if (p1 < 0) {
            Serial.println("[Dargy] Usage: SET_IP <static_ip> <gateway> [subnet]");
            return;
        }
        String ip = cmd.substring(7, p1);
        String gw = p2 > 0 ? cmd.substring(p1 + 1, p2) : cmd.substring(p1 + 1);
        String sn = p2 > 0 ? cmd.substring(p2 + 1) : "255.255.255.0";
        g_cfg.config().network.use_static_ip = true;
        g_cfg.config().network.static_ip = ip.c_str();
        g_cfg.config().network.gateway = gw.c_str();
        g_cfg.config().network.subnet = sn.c_str();
        g_cfg.saveNetworkToNvs();
        g_wifi.reconfigure();
        Serial.printf("[Dargy] Saved static IP %s (gw %s, sn %s)\n", ip.c_str(), gw.c_str(), sn.c_str());
        return;
    }
    if (cmd.equalsIgnoreCase("SET_DHCP")) {
        g_cfg.config().network.use_static_ip = false;
        g_cfg.saveNetworkToNvs();
        g_wifi.reconfigure();
        Serial.println("[Dargy] Switched STA to DHCP");
        return;
    }
    Serial.println("[Dargy] Commands: STATUS | SET_WIFI <ssid> <pass> | SET_IP <ip> <gw> [sn] | SET_DHCP | SIM_ON | SIM_OFF | RESET_AUTH");
}

void updateDisplay(uint64_t now_ms) {
    SensorSnapshot snap = activeSnapshot();
    const DrawerRecord* d = g_storage.findDrawer(DEFAULT_DRAWER_ID);
    const ItemRecord* item = (d && !d->active_item_id.empty()) ? g_storage.findItem(d->active_item_id) : nullptr;

    DisplayModel dm;
    dm.device_name = g_cfg.config().device_name;
    dm.weight_g = snap.net_weight_g;
    dm.stable = snap.stable;
    dm.sensor_connected = snap.sensor_connected;
    dm.sensor_health = snap.health;
    dm.estimated_qty = item ? item->quantity : -1;
    dm.drawer_open = snap.drawer_open;
    dm.led_on = g_lighting.isOn();
    dm.wifi_connected = g_wifi.isStaConnected();
    dm.ap_active = g_wifi.isApActive();
    dm.ip_address = g_wifi.activeIp().c_str();
    dm.camera_online = g_cam_state.online && g_cam_state.registered && ((now_ms - g_cam_state.last_seen_ms) <= 35000ULL);
    dm.simulation_mode = snap.simulated;

    if (!snap.sensor_connected && !snap.simulated) {
        dm.alert_msg = "LOAD CELL DISCONNECTED";
    } else if (!g_storage.isHealthy()) {
        dm.alert_msg = "STORAGE FAULT";
    } else if (!g_cam_state.last_error.empty()) {
        dm.alert_msg = "CAM: " + g_cam_state.last_error;
    }
    g_display.renderIfChanged(dm, now_ms);
}

void broadcastWsEvent(const std::string& event_name, const std::string& payload_json) {
    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("event", event_name);
    jb.keyValue("ts", static_cast<uint64_t>(millis()));
    jb.rawKeyValue("data", payload_json);
    jb.endObject();
    g_ws.broadcastText(jb.str());
}

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\n[Dargy] Booting Main Controller v" + String(FIRMWARE_VERSION));

    esp_task_wdt_init(10, true);
    esp_task_wdt_add(nullptr);

    if (!g_fs.mount(true)) {
        Serial.println("[Dargy] ERROR: LittleFS mount failed!");
    }
    g_cfg.load();
    g_storage.init();
    g_cam_state.device_id = g_cfg.config().auth.cam_device_id;

    g_lighting.syncConfig(g_cfg.config().lighting);
    g_lighting.begin();
    g_display.begin();

    if (const auto* d = g_storage.findDrawer(DEFAULT_DRAWER_ID)) {
        g_sensors.setEmptyContainerWeight(d->empty_container_g);
    }
    g_sensors.begin();
    g_wifi.begin();

    g_workflow.setHooks({
        [](const std::string&, const std::string& trigger) {
            std::string req_id, err;
            queueCameraCapture(trigger, req_id, err);
        },
        [](const std::string& ev, const std::string& payload) {
            broadcastWsEvent(ev, payload);
        }
    });

    RuntimeActions actions;
    actions.now_ms = []() -> uint64_t { return millis(); };
    actions.unix_or_uptime_s = []() -> uint64_t { return millis() / 1000ULL; };
    actions.get_snapshot = [](const std::string&) -> SensorSnapshot {
        return activeSnapshot();
    };
    actions.get_weight_history = [](const std::string&) -> std::vector<WeightSample> {
        if (DARGY_ALLOW_SIMULATION && g_cfg.config().sensor.simulation_mode) {
            return g_sim.history();
        }
        return g_sensors.getHistory();
    };
    actions.get_diagnostics = []() -> SystemDiagnostics {
        SystemDiagnostics d;
        d.uptime_ms = millis();
        d.free_heap = ESP.getFreeHeap();
        if (d.free_heap < g_min_heap) g_min_heap = d.free_heap;
        d.min_free_heap = g_min_heap;
        d.max_alloc_heap = ESP.getMaxAllocHeap();
        d.littlefs_total = g_fs.totalBytes();
        d.littlefs_used = g_fs.usedBytes();
        d.wifi_rssi = g_wifi.rssi();
        d.wifi_sta_connected = g_wifi.isStaConnected();
        d.wifi_ap_active = g_wifi.isApActive();
        d.active_ip = g_wifi.activeIp().c_str();
        d.wifi_mode = g_wifi.modeString().c_str();
        d.reset_reason = resetReasonString(esp_reset_reason());
        d.ws_clients = g_ws.clientCount();
        d.http_requests = g_web ? g_web->requestCount() : 0;
        return d;
    };
    actions.get_camera_state = []() -> CameraDeviceState {
        CameraDeviceState copy = g_cam_state;
        if (copy.registered && (millis() - copy.last_seen_ms) > 35000ULL) {
            copy.online = false;
        }
        return copy;
    };
    actions.update_camera_state = [](const CameraDeviceState& s) {
        g_cam_state = s;
    };
    actions.do_tare = [](const std::string& drawer_id, bool force, std::string& err) -> bool {
        int32_t tare_off = 0;
        bool ok = (DARGY_ALLOW_SIMULATION && g_cfg.config().sensor.simulation_mode)
                      ? g_sim.tare(force, tare_off, err)
                      : g_sensors.tare(force, tare_off, err);
        if (!ok) return false;
        g_cfg.config().sensor.tare_offset = tare_off;
        g_cfg.saveCalibrationToNvs();
        g_sensors.syncConfig();

        EventRecord evt;
        evt.ts = millis() / 1000ULL;
        evt.drawer_id = drawer_id;
        evt.type = "scale_tared";
        evt.source = g_cfg.config().sensor.simulation_mode ? "simulated" : "user";
        evt.detail = "Scale tared (offset=" + std::to_string(tare_off) + ")";
        g_storage.appendEvent(evt);
        return true;
    };
    actions.do_calibrate = [](const std::string& drawer_id, float known_g, std::string& err) -> bool {
        float factor = 420.0f;
        bool ok = (DARGY_ALLOW_SIMULATION && g_cfg.config().sensor.simulation_mode)
                      ? g_sim.calibrate(known_g, factor, g_cfg.config().sensor.tare_offset, err)
                      : g_sensors.calibrate(known_g, factor, err);
        if (!ok) return false;
        g_cfg.config().sensor.calibration_factor = factor;
        g_cfg.config().sensor.calibrated = true;
        g_cfg.config().sensor.calibration_ts = millis() / 1000ULL;
        g_cfg.saveCalibrationToNvs();
        g_sensors.syncConfig();

        EventRecord evt;
        evt.ts = millis() / 1000ULL;
        evt.drawer_id = drawer_id;
        evt.type = "sensor_calibrated";
        evt.source = g_cfg.config().sensor.simulation_mode ? "simulated" : "user";
        evt.detail = "Load cell calibrated with " + std::to_string(known_g) + "g mass";
        g_storage.appendEvent(evt);
        return true;
    };
    actions.do_lighting = [](const std::string&, bool on, uint8_t brightness, std::string&) -> bool {
        g_lighting.setManual(on, brightness, millis());
        g_sensors.setLightingState(g_lighting.isOn(), g_lighting.brightness());
        g_sim.setLighting(g_lighting.isOn(), g_lighting.brightness());
        return true;
    };
    actions.do_refresh = [](const std::string&) {
        g_lighting.syncConfig(g_cfg.config().lighting);
        g_sensors.syncConfig();
        updateDisplay(millis());
    };
    actions.request_capture = [](const std::string&, const std::string& trigger, std::string& req_id, std::string& err) -> bool {
        return queueCameraCapture(trigger, req_id, err);
    };
    actions.mark_capture_uploaded = [](const std::string& req_id) {
        if (req_id.empty() || req_id == g_cam_state.pending_request_id) {
            g_cam_state.capture_pending = false;
            g_cam_state.pending_request_id.clear();
            g_cam_state.pending_trigger.clear();
        }
    };
    actions.run_recognition = [](const CaptureRecord& cap, RecognitionRecord& out_rec) {
        out_rec = g_inventory.evaluateCapture(cap, millis() / 1000ULL, callExternalCvService);
    };
    actions.is_external_cv_available = []() -> bool {
        return g_cfg.config().camera.external_cv_enabled && g_external_cv_available;
    };
    actions.on_wifi_config_changed = []() { g_wifi.reconfigure(); };
    actions.broadcast_ws = [](const std::string& event_name, const std::string& payload_json) {
        broadcastWsEvent(event_name, payload_json);
    };
    actions.apply_sim_state = [](const std::string& body, std::string& err) -> bool {
        return g_sim.applySimStateJson(body, err);
    };

    g_router = new ApiRouter(g_cfg, g_storage, std::move(actions));
    g_web = new WebServerManager(*g_router, 80);
    g_web->setOtaCallbacks({
        [](const std::string& token) -> bool {
            return g_cfg.verifyDashboardToken(token);
        },
        []() -> std::string {
            return g_cam_state.ip_address;
        },
        []() -> std::string {
            return g_cfg.config().auth.cam_token;
        },
        [](const std::string& event_type, const std::string& detail) {
            EventRecord evt;
            evt.ts = millis() / 1000ULL;
            evt.drawer_id = DEFAULT_DRAWER_ID;
            evt.type = event_type;
            evt.source = "user";
            evt.detail = detail;
            g_storage.appendEvent(evt);
        }
    });

    g_ws.setOnConnectSnapshot([]() -> std::string {
        return g_router ? g_router->buildTelemetryWsJson(DEFAULT_DRAWER_ID) : "";
    });
    g_ws.begin();
    g_web->begin();

    EventRecord boot_evt;
    boot_evt.ts = millis() / 1000ULL;
    boot_evt.drawer_id = DEFAULT_DRAWER_ID;
    boot_evt.type = "system_boot";
    boot_evt.source = "system";
    boot_evt.detail = std::string("Dargy Main Controller booted (reset=") +
                      resetReasonString(esp_reset_reason()) + ")";
    g_storage.appendEvent(boot_evt);

    updateDisplay(millis());
    Serial.printf("[Dargy] Ready. IP=%s FreeHeap=%lu\n",
                  g_wifi.activeIp().c_str(),
                  static_cast<unsigned long>(ESP.getFreeHeap()));
}

void loop() {
    esp_task_wdt_reset();
    uint64_t now = millis();
    uint64_t ts_s = now / 1000ULL;

    while (Serial.available()) {
        char c = static_cast<char>(Serial.read());
        if (c == '\n' || c == '\r') {
            processSerialLine(g_serial_line);
            g_serial_line = "";
        } else if (g_serial_line.length() < 160) {
            g_serial_line += c;
        }
    }

    g_wifi.loop();
    if (g_web) g_web->loop();
    g_ws.loop();

    if (DARGY_ALLOW_SIMULATION && g_cfg.config().sensor.simulation_mode) {
        g_sim.tick(now);
        SensorSnapshot snap = activeSnapshot();
        if (snap.drawer_open != g_sim_prev_door_open) {
            g_sim_prev_door_open = snap.drawer_open;
            if (snap.drawer_open) {
                g_lighting.onDrawerOpened(now);
                g_workflow.onDrawerOpened(DEFAULT_DRAWER_ID, snap, now, ts_s);
            } else {
                g_lighting.onDrawerClosed(now);
                g_workflow.onDrawerClosed(DEFAULT_DRAWER_ID, snap, now, ts_s);
            }
        }
        g_workflow.tick(DEFAULT_DRAWER_ID, snap, now, ts_s);
    } else {
        DoorTransition dt = g_sensors.consumeDoorTransition();
        SensorSnapshot snap = activeSnapshot();
        if (dt.changed) {
            if (dt.now_open) {
                g_lighting.onDrawerOpened(now);
                g_workflow.onDrawerOpened(DEFAULT_DRAWER_ID, snap, now, ts_s);
            } else {
                g_lighting.onDrawerClosed(now);
                g_workflow.onDrawerClosed(DEFAULT_DRAWER_ID, snap, now, ts_s);
            }

            EventRecord evt;
            evt.ts = ts_s;
            evt.drawer_id = DEFAULT_DRAWER_ID;
            evt.type = dt.now_open ? "drawer_opened" : "drawer_closed";
            evt.source = "hardware";
            evt.detail = dt.now_open ? "Drawer opened (MC-31)" : "Drawer closed (MC-31)";
            g_storage.appendEvent(evt);
        }
        g_workflow.tick(DEFAULT_DRAWER_ID, snap, now, ts_s);
    }

    g_lighting.syncConfig(g_cfg.config().lighting);
    g_lighting.tick(now);
    g_sensors.setLightingState(g_lighting.isOn(), g_lighting.brightness());

    updateDisplay(now);

    if (now - g_last_ws_push_ms >= 1000) {
        g_last_ws_push_ms = static_cast<uint32_t>(now);
        if (g_ws.clientCount() > 0 && g_router) {
            g_ws.broadcastText(g_router->buildTelemetryWsJson(DEFAULT_DRAWER_ID));
        }
    }

    delay(2);
}
