#include "config/config_manager.h"
#include "inventory/inventory_engine.h"
#include "storage/esp_storage.h"
#include "storage/storage_manager.h"

#include <cassert>
#include <filesystem>
#include <iostream>

using namespace dargy;
namespace fs = std::filesystem;

namespace {

SensorSnapshot makeStableSnap(float weight_g, bool calibrated = true, bool connected = true) {
    SensorSnapshot s;
    s.ts_ms = 1000;
    s.weight_g = weight_g;
    s.net_weight_g = weight_g;
    s.stable = true;
    s.sensor_connected = connected;
    s.calibrated = calibrated;
    s.health = connected ? SensorHealth::OK : SensorHealth::DISCONNECTED;
    return s;
}

void testSingleItemQuantityAndDeadband() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_test_phase5_1").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore files(tmp_root);
    ConfigManager cfg(kv, files);
    cfg.load();
    cfg.config().sensor.deadband_g = 0.5f;

    StorageManager storage(files, cfg);
    storage.init();

    // Unit weight helper
    float uw = 0.0f;
    std::string err;
    assert(InventoryEngine::computeUnitWeight(85.0f, 10, uw, err));
    assert(uw > 8.49f && uw < 8.51f);

    ItemRecord pen;
    pen.id = "item-0001";
    pen.drawer_id = "drawer-1";
    pen.name = "Ballpoint Pen";
    pen.category = "Stationery";
    pen.quantity = 10;
    pen.unit_weight_g = 8.5f;
    pen.measured_weight_g = 85.0f;
    pen.source = "user_verified";
    assert(storage.upsertItem(pen));
    storage.findDrawer("drawer-1")->active_item_id = "item-0001";
    storage.saveDrawers();

    InventoryEngine engine(cfg, storage);

    // 1. Noise within deadband (< 0.5g) must NOT emit spurious inventory change
    EventRecord evt;
    bool modified = false;
    assert(!engine.reconcileWeightChange("drawer-1", 85.0f, makeStableSnap(85.25f), 100, evt, modified));
    assert(!modified);

    // 2. Removing 3 pens -> 85.0g to 59.5g -> qty updates from 10 to 7
    assert(engine.reconcileWeightChange("drawer-1", 85.0f, makeStableSnap(59.5f), 105, evt, modified));
    assert(modified);
    assert(evt.type == "quantity_decreased");
    assert(evt.delta_qty == -3);
    assert(storage.findItem("item-0001")->quantity == 7);
    assert(!storage.findItem("item-0001")->needs_verification);

    fs::remove_all(tmp_root);
}

void testMixedItemsAndProtectedUserVerifiedData() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_test_phase5_2").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore files(tmp_root);
    ConfigManager cfg(kv, files);
    cfg.load();

    StorageManager storage(files, cfg);
    storage.init();

    ItemRecord a;
    a.id = "item-0001";
    a.drawer_id = "drawer-1";
    a.name = "AA Battery";
    a.category = "Electronics";
    a.quantity = 4;
    a.unit_weight_g = 23.0f;
    a.source = "user_verified";
    assert(storage.upsertItem(a));
    storage.findDrawer("drawer-1")->active_item_id = "item-0001";
    storage.saveDrawers();

    InventoryEngine engine(cfg, storage);

    // Unexpected fractional weight (e.g. +11g -> 0.48 AA batteries -> large residual)
    // must NOT silently overwrite user_verified quantity with low-confidence guess!
    EventRecord evt;
    bool modified = false;
    assert(engine.reconcileWeightChange("drawer-1", 92.0f, makeStableSnap(103.0f), 200, evt, modified));
    assert(evt.type == "verification_required");
    assert(storage.findItem("item-0001")->quantity == 4);
    assert(storage.findItem("item-0001")->needs_verification);

    // Add second distinct item into same drawer -> mixed-item rule refuses weight-only counting
    ItemRecord b;
    b.id = "item-0002";
    b.drawer_id = "drawer-1";
    b.name = "USB Cable";
    b.category = "Electronics";
    b.quantity = 2;
    b.unit_weight_g = 30.0f;
    assert(storage.upsertItem(b));

    QuantityEstimate mixed = engine.estimateQuantity(a, makeStableSnap(152.0f), 2);
    assert(!mixed.valid);
    assert(mixed.needs_verification);

    fs::remove_all(tmp_root);
}

void testDrawerWorkflowAndRecognitionFallback() {
    std::string tmp_root = (fs::temp_directory_path() / "dargy_test_phase5_3").string();
    fs::remove_all(tmp_root);

    MemoryKeyValueStore kv;
    HostFileStore files(tmp_root);
    ConfigManager cfg(kv, files);
    cfg.load();
    cfg.config().camera.settle_delay_ms = 400;
    cfg.config().camera.capture_on_open = true;
    cfg.config().camera.capture_on_close = true;

    StorageManager storage(files, cfg);
    storage.init();

    ItemRecord bolt;
    bolt.id = "item-0001";
    bolt.drawer_id = "drawer-1";
    bolt.name = "M5 Bolt";
    bolt.category = "Tools";
    bolt.quantity = 5;
    bolt.unit_weight_g = 10.0f;
    bolt.measured_weight_g = 50.0f;
    bolt.source = "weight_estimated";
    assert(storage.upsertItem(bolt));
    storage.findDrawer("drawer-1")->active_item_id = "item-0001";
    storage.saveDrawers();

    InventoryEngine engine(cfg, storage);
    DrawerWorkflowFsm fsm(cfg, storage, engine);

    int capture_calls = 0;
    fsm.setHooks({
        [&](const std::string&, const std::string&) { ++capture_calls; },
        nullptr
    });

    SensorSnapshot open_snap = makeStableSnap(50.0f);
    open_snap.drawer_open = true;
    fsm.onDrawerOpened("drawer-1", open_snap, 1000, 1);
    // Before settle_delay_ms, no blur-prone capture should happen
    fsm.tick("drawer-1", open_snap, 1200, 1);
    assert(capture_calls == 0);
    // After settle_delay_ms, capture triggers
    fsm.tick("drawer-1", open_snap, 1450, 1);
    assert(capture_calls == 1);

    // User adds 3 bolts (50g -> 80g) and closes drawer
    SensorSnapshot closed_snap = makeStableSnap(80.0f);
    closed_snap.drawer_open = false;
    fsm.onDrawerClosed("drawer-1", closed_snap, 3000, 3);
    fsm.tick("drawer-1", closed_snap, 3500, 3);
    assert(capture_calls == 2);
    assert(fsm.state() == DrawerFsmState::IDLE);
    assert(storage.findItem("item-0001")->quantity == 8);

    // Recognition with external CV disabled must report unavailable & needs_verification
    CaptureRecord cap;
    cap.id = "cap-100";
    cap.drawer_id = "drawer-1";
    RecognitionRecord rec = engine.evaluateCapture(cap, 4);
    assert(!rec.external_cv_available);
    assert(rec.status == "needs_verification");
    assert(!rec.verified_by_user);

    // Recognition with external CV enabled & working sets matched + external_cv_available=true
    cfg.config().camera.external_cv_enabled = true;
    cfg.config().camera.external_cv_url = "http://192.168.1.50:5000/recognize";
    RecognitionRecord ext = engine.evaluateCapture(
        cap, 5,
        [](const CaptureRecord&, std::string& cat, std::string& item_id, float& conf, std::string&) {
            cat = "Tools";
            item_id = "item-0001";
            conf = 0.89f;
            return true;
        });
    assert(ext.external_cv_available);
    assert(ext.status == "matched");
    assert(ext.confidence > 0.85f);

    fs::remove_all(tmp_root);
}

}  // namespace

int main() {
    testSingleItemQuantityAndDeadband();
    testMixedItemsAndProtectedUserVerifiedData();
    testDrawerWorkflowAndRecognitionFallback();
    std::cout << "ALL PHASE 5 C++ INVENTORY TESTS PASSED\n";
    return 0;
}
