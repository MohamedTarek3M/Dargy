#pragma once

#include "../config/app_config.h"
#include "../sensors/sensor_types.h"
#include "../storage/storage_manager.h"

#include <cstdint>
#include <functional>
#include <string>

namespace dargy {

struct QuantityEstimate {
    bool valid = false;
    int32_t estimated_qty = 0;
    float confidence = 0.0f;
    float residual_g = 0.0f;
    bool needs_verification = true;
    std::string reason;
};

class InventoryEngine {
public:
    InventoryEngine(ConfigManager& cfg, StorageManager& storage);

    // Pure weight-based quantity estimation for a single item profile
    QuantityEstimate estimateQuantity(const ItemRecord& item,
                                      const SensorSnapshot& snap,
                                      size_t items_in_drawer) const;

    // Helper: derive unit weight from a user-counted stable batch
    static bool computeUnitWeight(float net_weight_g, int32_t known_count, float& out_unit_g, std::string& err);

    // Reconcile stable weight change after drawer event; returns true if inventory/event updated
    bool reconcileWeightChange(const std::string& drawer_id,
                               float pre_open_weight_g,
                               const SensorSnapshot& snap,
                               uint64_t ts_s,
                               EventRecord& out_event,
                               bool& out_inventory_modified);

    // Honest recognition record builder (delegates to external CV callback when available)
    using ExternalCvFn = std::function<bool(const CaptureRecord& cap,
                                            std::string& out_category,
                                            std::string& out_item_id,
                                            float& out_conf,
                                            std::string& out_err)>;

    RecognitionRecord evaluateCapture(const CaptureRecord& cap,
                                      uint64_t ts_s,
                                      const ExternalCvFn& external_cv = nullptr);

private:
    ConfigManager& cfg_;
    StorageManager& storage_;

    size_t countItemsInDrawer(const std::string& drawer_id) const;
};

enum class DrawerFsmState {
    IDLE,
    OPEN_SETTLING,
    OPEN_ACTIVE,
    CLOSED_SETTLING,
    RECONCILING
};

struct WorkflowHooks {
    std::function<void(const std::string& drawer_id, const std::string& trigger)> request_capture;
    std::function<void(const std::string& event_name, const std::string& json_payload)> notify_ws;
};

class DrawerWorkflowFsm {
public:
    DrawerWorkflowFsm(ConfigManager& cfg, StorageManager& storage, InventoryEngine& engine);

    void setHooks(WorkflowHooks hooks) { hooks_ = std::move(hooks); }
    void onDrawerOpened(const std::string& drawer_id, const SensorSnapshot& snap, uint64_t now_ms, uint64_t ts_s);
    void onDrawerClosed(const std::string& drawer_id, const SensorSnapshot& snap, uint64_t now_ms, uint64_t ts_s);
    void tick(const std::string& drawer_id, const SensorSnapshot& snap, uint64_t now_ms, uint64_t ts_s);

    DrawerFsmState state() const { return state_; }

private:
    ConfigManager& cfg_;
    StorageManager& storage_;
    InventoryEngine& engine_;
    WorkflowHooks hooks_;

    DrawerFsmState state_ = DrawerFsmState::IDLE;
    uint64_t state_entered_ms_ = 0;
    float pre_open_weight_g_ = 0.0f;
    bool open_capture_sent_ = false;
    bool close_capture_sent_ = false;
};

}  // namespace dargy
