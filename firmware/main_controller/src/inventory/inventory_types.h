#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dargy {

struct DrawerRecord {
    std::string id = "drawer-1";
    std::string name = "Main Storage Drawer";
    std::string active_item_id;
    float empty_container_g = 0.0f;
    std::string last_capture_id;
    uint64_t last_activity_ts = 0;
    uint64_t updated_at = 0;
};

struct ItemRecord {
    std::string id;
    std::string drawer_id = "drawer-1";
    std::string name;
    std::string category = "Miscellaneous";  // Electronics, Stationery, Tools, Miscellaneous, Unknown
    std::string description;
    int32_t quantity = 0;
    float unit_weight_g = 0.0f;
    float measured_weight_g = 0.0f;
    int32_t min_threshold = 0;
    std::string ref_image_path;
    float confidence = 0.0f;
    std::string source = "user_verified";    // user_verified, weight_estimated, vision_assisted, simulated
    bool needs_verification = false;
    uint64_t updated_at = 0;
};

struct EventRecord {
    std::string id;
    uint64_t ts = 0;
    std::string drawer_id = "drawer-1";
    std::string type;
    std::string source = "hardware";         // hardware, user, camera, system, simulated
    std::string detail;
    std::string item_id;
    float delta_g = 0.0f;
    int32_t delta_qty = 0;
};

struct CaptureRecord {
    std::string id;
    std::string drawer_id = "drawer-1";
    std::string path;
    uint32_t size_bytes = 0;
    std::string trigger;
    uint64_t ts = 0;
};

struct RecognitionRecord {
    std::string id;
    std::string capture_id;
    std::string drawer_id = "drawer-1";
    std::string status = "needs_verification"; // matched, uncertain, needs_verification, verified
    std::string predicted_category = "Unknown";
    std::string predicted_item_id;
    float confidence = 0.0f;
    std::string engine = "local_descriptor";
    bool external_cv_available = false;
    bool verified_by_user = false;
    uint64_t ts = 0;
};

struct CameraDeviceState {
    std::string device_id = "dargy-cam-1";
    std::string firmware_version;
    std::string ip_address;
    std::string camera_model = "OV2640";
    bool registered = false;
    bool online = false;
    uint64_t last_seen_ms = 0;
    int32_t rssi = 0;
    uint32_t free_heap = 0;
    uint32_t free_psram = 0;
    std::string last_error;
    bool capture_pending = false;
    std::string pending_request_id;
    std::string pending_trigger;
};

}  // namespace dargy
