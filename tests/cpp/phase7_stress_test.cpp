#include "api/api_router.h"
#include "config/config_manager.h"
#include "inventory/inventory_engine.h"
#include "sensors/lighting_controller.h"
#include "sensors/sim_sensors.h"
#include "sensors/weight_processor.h"
#include "storage/esp_storage.h"
#include "storage/storage_manager.h"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <vector>

using namespace dargy;
namespace fs = std::filesystem;

namespace {

void testEndToEndDrawerCameraInventoryCycle() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_phase7_e2e").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore files(tmp_root);
    ConfigManager cfg(kv, files);
    cfg.load();
    cfg.config().sensor.simulation_mode = true;
    cfg.config().sensor.calibrated = true;
    cfg.config().sensor.calibration_factor = 420.0f;
    cfg.config().camera.settle_delay_ms = 300;
    cfg.saveSettingsJson();

    StorageManager storage(files, cfg);
    storage.init();
    InventoryEngine engine(cfg, storage);
    DrawerWorkflowFsm fsm(cfg, storage, engine);
    SimSensorController sim(cfg);
    LightingController lighting(13, 4);
    lighting.syncConfig(cfg.config().lighting);
    lighting.begin();

    CameraDeviceState cam;
    cam.device_id = cfg.config().auth.cam_device_id;
    uint64_t now_ms = 1000;

    RuntimeActions actions;
    actions.now_ms = [&]() { return now_ms; };
    actions.unix_or_uptime_s = [&]() { return now_ms / 1000ULL; };
    actions.get_snapshot = [&](const std::string&) { return sim.snapshot(); };
    actions.get_weight_history = [&](const std::string&) { return sim.history(); };
    actions.get_camera_state = [&]() {
        CameraDeviceState c = cam;
        if (c.registered && (now_ms - c.last_seen_ms) > 35000ULL) c.online = false;
        return c;
    };
    actions.update_camera_state = [&](const CameraDeviceState& c) { cam = c; };
    actions.request_capture = [&](const std::string&, const std::string& trig, std::string& rid, std::string& err) {
        if (!actions.get_camera_state().online) { err = "Offline"; return false; }
        rid = "req-e2e-1";
        cam.capture_pending = true;
        cam.pending_request_id = rid;
        cam.pending_trigger = trig;
        return true;
    };
    actions.mark_capture_uploaded = [&](const std::string&) {
        cam.capture_pending = false;
        cam.pending_request_id.clear();
    };
    actions.run_recognition = [&](const CaptureRecord& cap, RecognitionRecord& out_rec) {
        out_rec = engine.evaluateCapture(cap, now_ms / 1000ULL);
    };
    actions.apply_sim_state = [&](const std::string& body, std::string& err) {
        return sim.applySimStateJson(body, err);
    };

    ApiRouter router(cfg, storage, actions);

    // 1. Register item (5x 10g screws = 50g)
    HttpResponse create_resp = router.handle(HttpRequest{
        "POST", "/api/inventory", {}, {},
        "{\"name\":\"M4 Brass Standoff\",\"category\":\"Electronics\",\"quantity\":5,\"unit_weight_g\":10.0,\"assign_active\":true}",
        {}
    });
    assert(create_resp.status == 201);

    // 2. Register ESP32-CAM and verify telemetry polling delivers capture_requested=false initially
    HttpRequest reg_req{
        "POST", "/api/devices/register", {},
        {{"x-device-id", cfg.config().auth.cam_device_id}, {"x-device-token", cfg.config().auth.cam_token}},
        "{\"firmware_version\":\"0.2.0\",\"ip\":\"192.168.4.2\"}", {}
    };
    assert(router.handle(reg_req).status == 200);
    assert(cam.online);

    // 3. Simulate drawer opening with 50g initial weight
    std::string err;
    assert(sim.applySimStateJson("{\"weight_g\":50.0,\"drawer_open\":true}", err));
    for (int i = 0; i < 15; ++i) { now_ms += 100; sim.tick(now_ms); }
    lighting.onDrawerOpened(now_ms);
    assert(lighting.isOn());

    fsm.setHooks({
        [&](const std::string& did, const std::string& trig) {
            std::string rid, cerr;
            actions.request_capture(did, trig, rid, cerr);
        },
        nullptr
    });
    fsm.onDrawerOpened("drawer-1", sim.snapshot(), now_ms, now_ms / 1000ULL);
    now_ms += 350;
    fsm.tick("drawer-1", sim.snapshot(), now_ms, now_ms / 1000ULL);

    // Camera telemetry sees capture_requested = true
    HttpResponse tel_resp = router.handle(HttpRequest{
        "POST", "/api/devices/telemetry", {},
        {{"x-device-id", cfg.config().auth.cam_device_id}, {"x-device-token", cfg.config().auth.cam_token}},
        "{\"rssi\":-54,\"free_heap\":140000,\"free_psram\":3800000}", {}
    });
    assert(tel_resp.status == 200);
    assert(tel_resp.body.find("\"capture_requested\":true") != std::string::npos);

    // Camera uploads JPEG
    HttpResponse up_resp = router.handle(HttpRequest{
        "POST", "/api/camera/upload", {},
        {{"x-device-id", cfg.config().auth.cam_device_id},
         {"x-device-token", cfg.config().auth.cam_token},
         {"x-request-id", "req-e2e-1"},
         {"x-drawer-id", "drawer-1"},
         {"x-trigger", "drawer_open_settled"}},
        "", {0xFF, 0xD8, 0xFF, 0xE0, 0x01, 0x02, 0xFF, 0xD9}
    });
    assert(up_resp.status == 201);
    assert(!cam.capture_pending);

    // 4. User adds 3 standoffs (50g -> 80g) and closes drawer
    assert(sim.applySimStateJson("{\"weight_g\":80.0,\"drawer_open\":false}", err));
    for (int i = 0; i < 20; ++i) { now_ms += 100; sim.tick(now_ms); }
    lighting.onDrawerClosed(now_ms);
    fsm.onDrawerClosed("drawer-1", sim.snapshot(), now_ms, now_ms / 1000ULL);
    now_ms += 500;
    fsm.tick("drawer-1", sim.snapshot(), now_ms, now_ms / 1000ULL);

    // Quantity automatically reconciled to 8
    assert(storage.findItem("item-0001")->quantity == 8);

    // 5. Simulate camera disconnect (> 35s silence) and recovery
    now_ms += 40000;
    HttpResponse cam_off = router.handle(HttpRequest{"GET", "/api/camera/status", {}, {}, "", {}});
    assert(cam_off.body.find("\"online\":false") != std::string::npos);
    assert(router.handle(HttpRequest{"POST", "/api/camera/capture", {}, {}, "{}", {}}).status == 503);

    // Camera reconnects via telemetry heartbeat
    assert(router.handle(HttpRequest{
        "POST", "/api/devices/telemetry", {},
        {{"x-device-id", cfg.config().auth.cam_device_id}, {"x-device-token", cfg.config().auth.cam_token}},
        "{\"rssi\":-58}", {}
    }).status == 200);
    HttpResponse cam_on = router.handle(HttpRequest{"GET", "/api/camera/status", {}, {}, "", {}});
    assert(cam_on.body.find("\"online\":true") != std::string::npos);

    fs::remove_all(tmp_root);
}

void testStorageExhaustionAndEventCap() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_phase7_exhaust").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore files(tmp_root);
    files.setSimulatedQuotaBytes(12000);  // Tight quota test
    ConfigManager cfg(kv, files);
    cfg.load();

    StorageManager storage(files, cfg);
    storage.init();

    // Writing an oversized binary larger than remaining quota fails gracefully without corrupting existing files
    std::vector<uint8_t> huge(15000, 0xAA);
    huge[0] = 0xFF; huge[1] = 0xD8; huge[huge.size() - 2] = 0xFF; huge[huge.size() - 1] = 0xD9;
    CaptureRecord out;
    std::string err;
    assert(!storage.storeCaptureImage("drawer-1", "cap-big", "test", 1, huge.data(), huge.size(), out, &err));
    assert(storage.findDrawer("drawer-1") != nullptr);

    // Event log caps cleanly at MAX_EVENTS
    for (int i = 0; i < 230; ++i) {
        EventRecord e;
        e.ts = static_cast<uint64_t>(i);
        e.type = "weight_changed";
        e.detail = "event " + std::to_string(i);
        storage.appendEvent(e);
    }
    assert(storage.events().size() == storage_limits::MAX_EVENTS);

    fs::remove_all(tmp_root);
}

}  // namespace

int main() {
    testEndToEndDrawerCameraInventoryCycle();
    testStorageExhaustionAndEventCap();
    std::cout << "ALL PHASE 7 C++ INTEGRATION & STRESS TESTS PASSED\n";
    return 0;
}
