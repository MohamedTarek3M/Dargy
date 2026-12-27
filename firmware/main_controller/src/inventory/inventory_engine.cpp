#include "inventory_engine.h"

#include "../utils/math_util.h"
#include "../utils/mini_json.h"

#include <cmath>
#include <cstdio>

namespace dargy {

InventoryEngine::InventoryEngine(ConfigManager& cfg, StorageManager& storage)
    : cfg_(cfg), storage_(storage) {}

size_t InventoryEngine::countItemsInDrawer(const std::string& drawer_id) const {
    size_t n = 0;
    for (const auto& it : storage_.items()) {
        if (it.drawer_id == drawer_id) ++n;
    }
    return n;
}

bool InventoryEngine::computeUnitWeight(float net_weight_g, int32_t known_count, float& out_unit_g, std::string& err) {
    if (known_count <= 0) {
        err = "known_count must be > 0";
        return false;
    }
    if (net_weight_g <= 0.05f) {
        err = "net_weight_g too small to compute unit weight";
        return false;
    }
    out_unit_g = net_weight_g / static_cast<float>(known_count);
    return true;
}

QuantityEstimate InventoryEngine::estimateQuantity(const ItemRecord& item,
                                                   const SensorSnapshot& snap,
                                                   size_t items_in_drawer) const {
    QuantityEstimate est;
    if (!snap.sensor_connected || snap.health == SensorHealth::DISCONNECTED ||
        snap.health == SensorHealth::INVALID_READING) {
        est.valid = false;
        est.needs_verification = true;
        est.reason = "Load cell unavailable or invalid";
        return est;
    }
    if (!snap.stable) {
        est.valid = false;
        est.needs_verification = true;
        est.reason = "Scale reading not yet stable";
        return est;
    }
    if (items_in_drawer > 1) {
        // Critical honesty rule: weight alone cannot split multiple mixed item types.
        est.valid = false;
        est.needs_verification = true;
        est.confidence = 0.25f;
        est.reason = "Multiple item types registered in drawer; visual/manual verification required";
        return est;
    }
    if (item.unit_weight_g <= 0.01f) {
        est.valid = false;
        est.needs_verification = true;
        est.confidence = 0.0f;
        est.reason = "Unit weight not configured";
        return est;
    }

    float net_g = (snap.net_weight_g > 0.0f) ? snap.net_weight_g : 0.0f;
    float exact_qty = net_g / item.unit_weight_g;
    int32_t rounded = static_cast<int32_t>(std::llround(exact_qty));
    float residual_g = std::fabs(net_g - static_cast<float>(rounded) * item.unit_weight_g);
    float residual_ratio = residual_g / item.unit_weight_g;

    est.valid = true;
    est.estimated_qty = rounded;
    est.residual_g = residual_g;
    est.needs_verification = false;

    float conf = 0.95f;
    if (!snap.calibrated) conf -= 0.20f;
    if (snap.simulated) conf = clampVal(conf, 0.0f, 0.95f);

    if (item.unit_weight_g < 0.25f) {
        // Very light objects on a 5kg load cell approach the ADC noise floor.
        conf -= 0.30f;
        est.needs_verification = true;
        est.reason = "Unit weight near 5kg load-cell resolution limit; verify count";
    }

    if (residual_ratio <= 0.12f) {
        // Strong match to integer multiple of unit weight
    } else if (residual_ratio <= 0.25f) {
        conf -= 0.18f;
    } else {
        conf -= 0.45f;
        est.needs_verification = true;
        est.reason = "Measured weight deviates from integer unit-weight multiple";
    }

    est.confidence = clampVal(conf, 0.10f, 0.98f);
    if (est.confidence < 0.70f) {
        est.needs_verification = true;
    }
    return est;
}

bool InventoryEngine::reconcileWeightChange(const std::string& drawer_id,
                                            float pre_open_weight_g,
                                            const SensorSnapshot& snap,
                                            uint64_t ts_s,
                                            EventRecord& out_event,
                                            bool& out_inventory_modified) {
    out_inventory_modified = false;
    auto* drawer = storage_.findDrawer(drawer_id);
    if (!drawer) return false;

    if (!snap.sensor_connected || !snap.stable) {
        out_event.ts = ts_s;
        out_event.drawer_id = drawer_id;
        out_event.type = snap.sensor_connected ? "weight_unstable" : "sensor_disconnected";
        out_event.source = snap.simulated ? "simulated" : "hardware";
        out_event.detail = snap.sensor_connected ? "Drawer closed but weight did not settle"
                                                 : "Load cell disconnected during drawer cycle";
        storage_.appendEvent(out_event);
        return true;
    }

    float delta_g = snap.net_weight_g - pre_open_weight_g;
    if (std::fabs(delta_g) < cfg_.config().sensor.deadband_g) {
        // Ignore tiny noise fluctuations below deadband
        drawer->last_activity_ts = ts_s;
        storage_.saveDrawers();
        return false;
    }

    size_t item_count = countItemsInDrawer(drawer_id);
    ItemRecord* active_item = drawer->active_item_id.empty() ? nullptr : storage_.findItem(drawer->active_item_id);

    out_event.ts = ts_s;
    out_event.drawer_id = drawer_id;
    out_event.delta_g = std::round(delta_g * 100.0f) / 100.0f;
    out_event.source = snap.simulated ? "simulated" : "hardware";

    if (item_count > 1 || !active_item) {
        out_event.type = "weight_changed";
        out_event.detail = (item_count > 1)
                               ? "Weight changed in mixed-item drawer; user verification required"
                               : "Weight changed with no active item assigned to drawer";
        storage_.appendEvent(out_event);
        drawer->last_activity_ts = ts_s;
        storage_.saveDrawers();
        return true;
    }

    QuantityEstimate est = estimateQuantity(*active_item, snap, item_count);
    if (!est.valid) {
        out_event.type = "verification_required";
        out_event.item_id = active_item->id;
        out_event.detail = est.reason;
        storage_.appendEvent(out_event);
        return true;
    }

    int32_t prev_qty = active_item->quantity;
    int32_t delta_qty = est.estimated_qty - prev_qty;

    // Never silently overwrite reliable user-verified data with low-confidence estimates
    if (active_item->source == "user_verified" && est.needs_verification) {
        active_item->needs_verification = true;
        active_item->measured_weight_g = snap.net_weight_g;
        active_item->updated_at = ts_s;
        storage_.saveItems();

        out_event.type = "verification_required";
        out_event.item_id = active_item->id;
        out_event.delta_qty = delta_qty;
        out_event.detail = "Unexpected weight delta (" + std::to_string(delta_g) + "g); confirm quantity";
        storage_.appendEvent(out_event);
        out_inventory_modified = true;
        return true;
    }

    active_item->quantity = est.estimated_qty;
    active_item->measured_weight_g = snap.net_weight_g;
    active_item->confidence = est.confidence;
    active_item->needs_verification = est.needs_verification;
    active_item->source = snap.simulated ? "simulated" : "weight_estimated";
    active_item->updated_at = ts_s;
    storage_.saveItems();
    out_inventory_modified = true;

    drawer->last_activity_ts = ts_s;
    drawer->updated_at = ts_s;
    storage_.saveDrawers();

    out_event.item_id = active_item->id;
    out_event.delta_qty = delta_qty;
    if (delta_qty > 0) out_event.type = "quantity_increased";
    else if (delta_qty < 0) out_event.type = "quantity_decreased";
    else out_event.type = "weight_changed";

    char d_buf[128];
    std::snprintf(d_buf, sizeof(d_buf), "%s: qty %ld -> %ld (delta %.2fg, conf %.0f%%)",
                  active_item->name.c_str(),
                  static_cast<long>(prev_qty),
                  static_cast<long>(est.estimated_qty),
                  delta_g,
                  est.confidence * 100.0f);
    out_event.detail = d_buf;
    storage_.appendEvent(out_event);
    return true;
}

RecognitionRecord InventoryEngine::evaluateCapture(const CaptureRecord& cap,
                                                   uint64_t ts_s,
                                                   const ExternalCvFn& external_cv) {
    RecognitionRecord rec;
    rec.id = "rec-" + cap.id;
    rec.capture_id = cap.id;
    rec.drawer_id = cap.drawer_id;
    rec.ts = ts_s;
    rec.verified_by_user = false;

    const auto& cam_cfg = cfg_.config().camera;
    if (cam_cfg.external_cv_enabled && !cam_cfg.external_cv_url.empty() && external_cv) {
        std::string cat, item_id, err;
        float conf = 0.0f;
        if (external_cv(cap, cat, item_id, conf, err)) {
            rec.engine = "external_cv";
            rec.external_cv_available = true;
            rec.predicted_category = cat.empty() ? "Unknown" : cat;
            rec.predicted_item_id = item_id;
            rec.confidence = clampVal(conf, 0.0f, 1.0f);
            rec.status = (rec.confidence >= 0.75f) ? "matched" : "uncertain";
            storage_.appendRecognition(rec);
            return rec;
        }
    }

    // Honest local fallback: do not fabricate high-confidence classification without a CV model.
    rec.engine = "local_context";
    rec.external_cv_available = false;
    const auto* d = storage_.findDrawer(cap.drawer_id);
    const auto* item = (d && !d->active_item_id.empty()) ? storage_.findItem(d->active_item_id) : nullptr;
    if (item && countItemsInDrawer(cap.drawer_id) == 1) {
        rec.predicted_category = item->category;
        rec.predicted_item_id = item->id;
        rec.confidence = 0.45f;  // Contextual candidate only — requires user verification
    } else {
        rec.predicted_category = "Unknown";
        rec.confidence = 0.0f;
    }
    rec.status = "needs_verification";
    storage_.appendRecognition(rec);
    return rec;
}

DrawerWorkflowFsm::DrawerWorkflowFsm(ConfigManager& cfg, StorageManager& storage, InventoryEngine& engine)
    : cfg_(cfg), storage_(storage), engine_(engine) {}

void DrawerWorkflowFsm::onDrawerOpened(const std::string& drawer_id,
                                       const SensorSnapshot& snap,
                                       uint64_t now_ms,
                                       uint64_t ts_s) {
    (void)drawer_id;
    (void)ts_s;
    pre_open_weight_g_ = snap.sensor_connected ? snap.net_weight_g : 0.0f;
    state_ = DrawerFsmState::OPEN_SETTLING;
    state_entered_ms_ = now_ms;
    open_capture_sent_ = false;
    close_capture_sent_ = false;
}

void DrawerWorkflowFsm::onDrawerClosed(const std::string& drawer_id,
                                       const SensorSnapshot& snap,
                                       uint64_t now_ms,
                                       uint64_t ts_s) {
    (void)drawer_id;
    (void)snap;
    (void)ts_s;
    state_ = DrawerFsmState::CLOSED_SETTLING;
    state_entered_ms_ = now_ms;
    close_capture_sent_ = false;
}

void DrawerWorkflowFsm::tick(const std::string& drawer_id,
                             const SensorSnapshot& snap,
                             uint64_t now_ms,
                             uint64_t ts_s) {
    const auto& cam = cfg_.config().camera;

    if (state_ == DrawerFsmState::OPEN_SETTLING) {
        if ((now_ms - state_entered_ms_) >= cam.settle_delay_ms) {
            if (cam.capture_on_open && !open_capture_sent_ && hooks_.request_capture) {
                hooks_.request_capture(drawer_id, "drawer_open_settled");
                open_capture_sent_ = true;
            }
            state_ = DrawerFsmState::OPEN_ACTIVE;
        }
        return;
    }

    if (state_ == DrawerFsmState::CLOSED_SETTLING) {
        bool settled = snap.stable && ((now_ms - state_entered_ms_) >= cam.settle_delay_ms);
        bool timed_out = (now_ms - state_entered_ms_) >= 5000ULL;
        if (!settled && !timed_out) return;

        if (cam.capture_on_close && !close_capture_sent_ && hooks_.request_capture) {
            hooks_.request_capture(drawer_id, "drawer_closed_settled");
            close_capture_sent_ = true;
        }

        EventRecord evt;
        bool inv_modified = false;
        if (engine_.reconcileWeightChange(drawer_id, pre_open_weight_g_, snap, ts_s, evt, inv_modified)) {
            if (hooks_.notify_ws) {
                json::Builder jb(192);
                jb.beginObject();
                jb.keyValue("type", evt.type);
                jb.keyValue("drawer_id", drawer_id);
                jb.keyValue("delta_g", static_cast<double>(evt.delta_g), 2);
                jb.keyValue("inventory_modified", inv_modified);
                jb.endObject();
                hooks_.notify_ws("drawer_event", jb.str());
            }
        }
        state_ = DrawerFsmState::IDLE;
    }
}

}  // namespace dargy
