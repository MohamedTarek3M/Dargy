#include "config/config_manager.h"
#include "sensors/sim_sensors.h"
#include "storage/esp_storage.h"
#include "storage/storage_manager.h"
#include "api/api_router.h"
#include "utils/crypto_util.h"
#include "utils/mini_json.h"

#include <cassert>
#include <filesystem>
#include <iostream>

using namespace dargy;
namespace fs = std::filesystem;

namespace {

void testMiniJsonRoundTripAndMalformed() {
    json::Builder jb;
    jb.beginObject();
    jb.keyValue("name", "Resistor \"10k\"\nLine2");
    jb.keyValue("qty", 42);
    jb.keyValue("weight", 12.345, 3);
    jb.keyValue("ok", true);
    jb.keyNull("opt");
    jb.key("arr");
    jb.beginArray();
    jb.value(1.5, 1);
    jb.value("abc");
    jb.endArray();
    jb.endObject();

    json::Value v;
    std::string err;
    assert(json::parse(jb.str(), v, &err));
    assert(v.isObject());
    assert(v.getString("name") == "Resistor \"10k\"\nLine2");
    assert(v.getInt("qty") == 42);
    assert(v.getBool("ok") == true);
    assert(v.get("opt")->isNull());
    assert(v.get("arr")->arr_val.size() == 2);

    // Malformed payloads must fail cleanly
    json::Value bad;
    assert(!json::parse("{bad", bad, &err));
    assert(!json::parse("{\"a\":1} trailing", bad, &err));
    assert(!json::parse("[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]", bad, &err));
}

void testCryptoAndJpegValidation() {
    // RFC 6455 section 1.3 official test vector
    std::string accept = crypto::webSocketAcceptKey("dGhlIHNhbXBsZSBub25jZQ==");
    assert(accept == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

    std::vector<uint8_t> valid_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
    assert(crypto::isValidJpegBuffer(valid_jpg.data(), valid_jpg.size()));

    std::vector<uint8_t> bad_jpg = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A};
    assert(!crypto::isValidJpegBuffer(bad_jpg.data(), bad_jpg.size()));
}

void testConfigStorageAndBackupRestore() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_test_phase2").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore file_store(tmp_root);
    ConfigManager cfg(kv, file_store);
    assert(cfg.load());

    // Device token must be auto-generated, non-empty, never hardcoded
    assert(!cfg.config().auth.cam_token.empty());

    // Orphan .tmp cleanup and corruption recovery
    assert(file_store.writeTextAtomic("/data/items.json", "{CORRUPTED JSON"));
    assert(file_store.writeTextAtomic("/data/orphan.tmp", "partial"));

    StorageManager storage(file_store, cfg);
    assert(storage.init());
    assert(storage.recoveredFromCorruption());
    assert(!file_store.exists("/data/orphan.tmp"));
    assert(storage.findDrawer("drawer-1") != nullptr);
    assert(storage.items().empty());  // Zero hardcoded items

    // Quota exhaustion test: bounded capture ring buffer evicts old JPEGs cleanly
    std::vector<uint8_t> fake_jpg = {0xFF, 0xD8, 0xFF, 0xE0, 0x12, 0x34, 0xFF, 0xD9};
    for (int i = 1; i <= 8; ++i) {
        CaptureRecord rec;
        std::string err;
        assert(storage.storeCaptureImage("drawer-1", "cap-" + std::to_string(i), "test",
                                         static_cast<uint64_t>(100 + i), fake_jpg.data(),
                                         fake_jpg.size(), rec, &err));
    }
    assert(storage.captures().size() == storage_limits::MAX_CAPTURES);
    assert(storage.findCapture("cap-1") == nullptr);
    assert(storage.findCapture("cap-8") != nullptr);

    // Backup & restore preserving connectivity safety
    ItemRecord item;
    item.id = "item-0001";
    item.drawer_id = "drawer-1";
    item.name = "M3 Hex Nuts";
    item.category = "Tools";
    item.quantity = 50;
    item.unit_weight_g = 0.42f;
    assert(storage.upsertItem(item));

    std::string backup = storage.exportBackupJson(999);
    assert(storage.deleteItem("item-0001"));
    assert(storage.items().empty());

    std::string rerr;
    assert(storage.importRestoreJson(backup, rerr));
    assert(storage.items().size() == 1);
    assert(storage.items()[0].name == "M3 Hex Nuts");

    fs::remove_all(tmp_root);
}

void testApiRouterSecurityAndSimulation() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_test_api2").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore file_store(tmp_root);
    ConfigManager cfg(kv, file_store);
    cfg.load();
    cfg.config().network.sta_pass = "SuperSecretWifiPass";
    cfg.setDashboardPin("4321");
    cfg.saveNetworkToNvs();
    cfg.saveAuthToNvs();

    StorageManager storage(file_store, cfg);
    storage.init();

    SimSensorController sim(cfg);
    CameraDeviceState cam_state;
    cam_state.device_id = cfg.config().auth.cam_device_id;

    RuntimeActions actions;
    actions.now_ms = []() { return 5000ULL; };
    actions.unix_or_uptime_s = []() { return 5ULL; };
    actions.get_snapshot = [&](const std::string&) { return sim.snapshot(); };
    actions.get_weight_history = [&](const std::string&) { return sim.history(); };
    actions.get_camera_state = [&]() { return cam_state; };
    actions.update_camera_state = [&](const CameraDeviceState& s) { cam_state = s; };
    actions.apply_sim_state = [&](const std::string& body, std::string& err) {
        return sim.applySimStateJson(body, err);
    };

    ApiRouter router(cfg, storage, actions);

    // 1. Settings never leaks Wi-Fi password or PIN
    {
        HttpRequest req{"GET", "/api/settings", {}, {}, "", {}};
        HttpResponse resp = router.handle(req);
        assert(resp.status == 200);
        assert(resp.body.find("SuperSecretWifiPass") == std::string::npos);
        assert(resp.body.find("4321") == std::string::npos);
        assert(resp.body.find("\"sta_password_configured\":true") != std::string::npos);
    }

    // 2. Health reports battery monitoring unavailable truthfully
    {
        HttpRequest req{"GET", "/api/health", {}, {}, "", {}};
        HttpResponse resp = router.handle(req);
        assert(resp.status == 200);
        assert(resp.body.find("\"monitoring_available\":false") != std::string::npos);
    }

    // 3. Unauthorized write rejected with 401
    {
        HttpRequest req{"POST", "/api/inventory", {}, {}, "{\"name\":\"Pen\"}", {}};
        HttpResponse resp = router.handle(req);
        assert(resp.status == 401);
    }

    // 4. Authorized create + simulation isolation check
    {
        HttpRequest req{"POST", "/api/inventory", {}, {{"authorization", "Bearer 4321"}},
                        "{\"name\":\"Blue Pen\",\"category\":\"Stationery\",\"quantity\":4,\"unit_weight_g\":8.5}", {}};
        HttpResponse resp = router.handle(req);
        assert(resp.status == 201);
    }
    {
        // Sim endpoint blocked when simulation_mode == false
        HttpRequest req{"POST", "/api/sim/state", {}, {{"authorization", "Bearer 4321"}},
                        "{\"weight_g\":34.0}", {}};
        HttpResponse resp = router.handle(req);
        assert(resp.status == 403);
    }
    {
        // Enable simulation mode, inject simulated weight, verify telemetry reflects "simulated"
        HttpRequest set_req{"PUT", "/api/settings", {}, {{"authorization", "Bearer 4321"}},
                            "{\"sensor\":{\"simulation_mode\":true}}", {}};
        assert(router.handle(set_req).status == 200);

        HttpRequest sim_req{"POST", "/api/sim/state", {}, {{"authorization", "Bearer 4321"}},
                            "{\"weight_g\":34.0,\"drawer_open\":true}", {}};
        assert(router.handle(sim_req).status == 200);
        sim.tick(100);
        sim.tick(200);
        sim.tick(300);

        HttpResponse dash = router.handle(HttpRequest{"GET", "/api/dashboard", {}, {}, "", {}});
        assert(dash.status == 200);
        assert(dash.body.find("\"source\":\"simulated\"") != std::string::npos);
        assert(dash.body.find("\"simulation_mode\":true") != std::string::npos);
    }

    // 5. Camera upload auth + duplicate request rejection + JPEG validation
    {
        HttpRequest bad_auth{"POST", "/api/camera/upload", {},
                             {{"x-device-id", cfg.config().auth.cam_device_id},
                              {"x-device-token", "wrong-token"}},
                             "", {0xFF, 0xD8, 0xFF, 0xD9}};
        assert(router.handle(bad_auth).status == 401);

        HttpRequest bad_img{"POST", "/api/camera/upload", {},
                            {{"x-device-id", cfg.config().auth.cam_device_id},
                             {"x-device-token", cfg.config().auth.cam_token},
                             {"x-request-id", "r1"}},
                            "", {0x00, 0x01, 0x02}};
        assert(router.handle(bad_img).status == 400);

        // A rejected upload must not poison its request id: retrying with a valid JPEG succeeds.
        HttpRequest retried_img = bad_img;
        retried_img.binary_body = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9};
        assert(router.handle(retried_img).status == 201);

        HttpRequest ok_img{"POST", "/api/camera/upload", {},
                           {{"x-device-id", cfg.config().auth.cam_device_id},
                            {"x-device-token", cfg.config().auth.cam_token},
                            {"x-request-id", "r2"},
                            {"x-drawer-id", "drawer-1"}},
                           "", {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0xFF, 0xD9}};
        assert(router.handle(ok_img).status == 201);
        // Duplicate request id returns 200 duplicate=true without storing second copy
        HttpResponse dup = router.handle(ok_img);
        assert(dup.status == 200);
        assert(dup.body.find("\"duplicate\":true") != std::string::npos);
        assert(storage.captures().size() == 2);
    }

    fs::remove_all(tmp_root);
}

}  // namespace

int main() {
    testMiniJsonRoundTripAndMalformed();
    testCryptoAndJpegValidation();
    testConfigStorageAndBackupRestore();
    testApiRouterSecurityAndSimulation();
    std::cout << "ALL PHASE 2 C++ TESTS PASSED\n";
    return 0;
}
