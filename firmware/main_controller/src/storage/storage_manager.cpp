#include "storage_manager.h"

#include "../utils/crypto_util.h"
#include "../utils/math_util.h"
#include "../utils/mini_json.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace dargy {

namespace {

constexpr const char* DRAWERS_PATH      = "/data/drawers.json";
constexpr const char* ITEMS_PATH        = "/data/items.json";
constexpr const char* EVENTS_PATH       = "/data/events.jsonl";
constexpr const char* CAPTURES_IDX_PATH = "/images/captures/captures_index.json";
constexpr const char* RECOGNITION_PATH  = "/data/recognition.json";

bool isValidCategory(const std::string& cat) {
    return cat == "Electronics" || cat == "Stationery" || cat == "Tools" ||
           cat == "Miscellaneous" || cat == "Unknown";
}

bool isValidItemIdSafe(const std::string& id) {
    if (id.empty() || id.size() > 40) return false;
    for (char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

}  // namespace

StorageManager::StorageManager(IFileStore& fs, ConfigManager& cfg)
    : fs_(fs), cfg_(cfg) {}

bool StorageManager::init() {
    fs_.ensureDir("/config");
    fs_.ensureDir("/data");
    fs_.ensureDir("/images");
    fs_.ensureDir("/images/captures");
    fs_.ensureDir("/images/refs");
    fs_.ensureDir("/www");

    // Remove any partial .tmp files left behind by an unexpected power loss.
    fs_.cleanupTempFiles("/config");
    fs_.cleanupTempFiles("/data");
    fs_.cleanupTempFiles("/images");

    bool ok = true;
    ok &= loadDrawers();
    ok &= loadItems();
    ok &= loadEvents();
    ok &= loadCaptures();
    ok &= loadRecognitions();
    healthy_ = ok;
    return ok;
}

DrawerRecord* StorageManager::findDrawer(const std::string& id) {
    for (auto& d : drawers_) {
        if (d.id == id) return &d;
    }
    return nullptr;
}

const DrawerRecord* StorageManager::findDrawer(const std::string& id) const {
    for (const auto& d : drawers_) {
        if (d.id == id) return &d;
    }
    return nullptr;
}

bool StorageManager::loadDrawers() {
    drawers_.clear();
    std::string raw;
    if (fs_.exists(DRAWERS_PATH) && fs_.readText(DRAWERS_PATH, raw)) {
        json::Value root;
        if (json::parse(raw, root) && root.isObject()) {
            const auto* arr = root.get("drawers");
            if (arr && arr->isArray()) {
                for (const auto& el : arr->arr_val) {
                    if (!el.isObject()) continue;
                    DrawerRecord d;
                    d.id = el.getString("id", DEFAULT_DRAWER_ID);
                    d.name = el.getString("name", DEFAULT_DRAWER_NAME);
                    d.active_item_id = el.getString("active_item_id", "");
                    d.empty_container_g = static_cast<float>(el.getDouble("empty_container_g", 0.0));
                    d.last_capture_id = el.getString("last_capture_id", "");
                    d.last_activity_ts = static_cast<uint64_t>(el.getInt("last_activity_ts", 0));
                    d.updated_at = static_cast<uint64_t>(el.getInt("updated_at", 0));
                    if (!d.id.empty()) drawers_.push_back(std::move(d));
                }
            }
        } else {
            recovered_corruption_ = true;
        }
    }

    if (drawers_.empty()) {
        DrawerRecord d;
        d.id = DEFAULT_DRAWER_ID;
        d.name = DEFAULT_DRAWER_NAME;
        drawers_.push_back(std::move(d));
        return saveDrawers();
    }
    return true;
}

bool StorageManager::saveDrawers() {
    json::Builder jb(512);
    jb.beginObject();
    jb.keyValue("schema_version", 1);
    jb.key("drawers");
    jb.beginArray();
    for (const auto& d : drawers_) {
        jb.beginObject();
        jb.keyValue("id", d.id);
        jb.keyValue("name", d.name);
        if (d.active_item_id.empty()) jb.keyNull("active_item_id");
        else jb.keyValue("active_item_id", d.active_item_id);
        jb.keyValue("empty_container_g", static_cast<double>(d.empty_container_g), 2);
        if (d.last_capture_id.empty()) jb.keyNull("last_capture_id");
        else jb.keyValue("last_capture_id", d.last_capture_id);
        jb.keyValue("last_activity_ts", d.last_activity_ts);
        jb.keyValue("updated_at", d.updated_at);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return fs_.writeTextAtomic(DRAWERS_PATH, jb.str());
}

ItemRecord* StorageManager::findItem(const std::string& id) {
    for (auto& it : items_) {
        if (it.id == id) return &it;
    }
    return nullptr;
}

const ItemRecord* StorageManager::findItem(const std::string& id) const {
    for (const auto& it : items_) {
        if (it.id == id) return &it;
    }
    return nullptr;
}

bool StorageManager::loadItems() {
    items_.clear();
    std::string raw;
    if (fs_.exists(ITEMS_PATH) && fs_.readText(ITEMS_PATH, raw)) {
        json::Value root;
        if (json::parse(raw, root) && root.isObject()) {
            const auto* arr = root.get("items");
            if (arr && arr->isArray()) {
                for (const auto& el : arr->arr_val) {
                    if (!el.isObject()) continue;
                    ItemRecord it;
                    it.id = el.getString("id", "");
                    it.drawer_id = el.getString("drawer_id", DEFAULT_DRAWER_ID);
                    it.name = el.getString("name", "");
                    it.category = el.getString("category", "Miscellaneous");
                    if (!isValidCategory(it.category)) it.category = "Unknown";
                    it.description = el.getString("description", "");
                    it.quantity = static_cast<int32_t>(std::max<int64_t>(0, el.getInt("quantity", 0)));
                    it.unit_weight_g = static_cast<float>(std::max(0.0, el.getDouble("unit_weight_g", 0.0)));
                    it.measured_weight_g = static_cast<float>(std::max(0.0, el.getDouble("measured_weight_g", 0.0)));
                    it.min_threshold = static_cast<int32_t>(std::max<int64_t>(0, el.getInt("min_threshold", 0)));
                    it.ref_image_path = el.getString("ref_image", "");
                    it.confidence = static_cast<float>(clampVal(el.getDouble("confidence", 0.0), 0.0, 1.0));
                    it.source = el.getString("source", "user_verified");
                    it.needs_verification = el.getBool("needs_verification", false);
                    it.updated_at = static_cast<uint64_t>(el.getInt("updated_at", 0));
                    if (isValidItemIdSafe(it.id) && !it.name.empty()) {
                        items_.push_back(std::move(it));
                    }
                    if (items_.size() >= storage_limits::MAX_ITEMS) break;
                }
            }
            return true;
        }
        recovered_corruption_ = true;
    }
    return saveItems();
}

bool StorageManager::saveItems() {
    json::Builder jb(1024);
    jb.beginObject();
    jb.keyValue("schema_version", 1);
    jb.key("items");
    jb.beginArray();
    for (const auto& it : items_) {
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
        if (it.ref_image_path.empty()) jb.keyNull("ref_image");
        else jb.keyValue("ref_image", it.ref_image_path);
        jb.keyValue("confidence", static_cast<double>(it.confidence), 2);
        jb.keyValue("source", it.source);
        jb.keyValue("needs_verification", it.needs_verification);
        jb.keyValue("updated_at", it.updated_at);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return fs_.writeTextAtomic(ITEMS_PATH, jb.str());
}

bool StorageManager::upsertItem(const ItemRecord& item, std::string* err) {
    if (!isValidItemIdSafe(item.id)) {
        if (err) *err = "Invalid item id";
        return false;
    }
    if (item.name.empty() || item.name.size() > 64) {
        if (err) *err = "Item name must be 1..64 chars";
        return false;
    }
    if (!isValidCategory(item.category)) {
        if (err) *err = "Invalid category";
        return false;
    }
    for (auto& existing : items_) {
        if (existing.id == item.id) {
            existing = item;
            return saveItems();
        }
    }
    if (items_.size() >= storage_limits::MAX_ITEMS) {
        if (err) *err = "Maximum item capacity reached";
        return false;
    }
    items_.push_back(item);
    return saveItems();
}

bool StorageManager::deleteItem(const std::string& id) {
    auto it = std::remove_if(items_.begin(), items_.end(), [&](const ItemRecord& r) { return r.id == id; });
    if (it == items_.end()) return false;
    std::string ref_path = it->ref_image_path;
    items_.erase(it, items_.end());
    if (!ref_path.empty() && fs_.exists(ref_path)) {
        fs_.removeFile(ref_path);
    }
    for (auto& d : drawers_) {
        if (d.active_item_id == id) {
            d.active_item_id.clear();
            saveDrawers();
        }
    }
    return saveItems();
}

bool StorageManager::loadEvents() {
    events_.clear();
    std::string raw;
    if (!fs_.exists(EVENTS_PATH)) {
        return rewriteEventsFile();
    }
    if (!fs_.readText(EVENTS_PATH, raw)) {
        recovered_corruption_ = true;
        return rewriteEventsFile();
    }

    std::istringstream iss(raw);
    std::string line;
    bool had_bad_line = false;
    while (std::getline(iss, line)) {
        if (line.empty()) continue;
        json::Value obj;
        if (!json::parse(line, obj) || !obj.isObject()) {
            had_bad_line = true;
            continue;
        }
        EventRecord e;
        e.id = obj.getString("id", "");
        e.ts = static_cast<uint64_t>(obj.getInt("ts", 0));
        e.drawer_id = obj.getString("drawer_id", DEFAULT_DRAWER_ID);
        e.type = obj.getString("type", "system");
        e.source = obj.getString("source", "system");
        e.detail = obj.getString("detail", "");
        e.item_id = obj.getString("item_id", "");
        e.delta_g = static_cast<float>(obj.getDouble("delta_g", 0.0));
        e.delta_qty = static_cast<int32_t>(obj.getInt("delta_qty", 0));
        if (!e.id.empty()) {
            events_.push_back(std::move(e));
        }
    }
    if (had_bad_line) recovered_corruption_ = true;

    if (events_.size() > storage_limits::MAX_EVENTS) {
        size_t drop = events_.size() - storage_limits::MAX_EVENTS;
        events_.erase(events_.begin(), events_.begin() + static_cast<ptrdiff_t>(drop));
        rewriteEventsFile();
    } else if (had_bad_line) {
        rewriteEventsFile();
    }
    next_event_seq_ = static_cast<uint32_t>(events_.size() + 1);
    return true;
}

namespace {
std::string serializeEventLine(const EventRecord& e) {
    json::Builder jb(192);
    jb.beginObject();
    jb.keyValue("id", e.id);
    jb.keyValue("ts", e.ts);
    jb.keyValue("drawer_id", e.drawer_id);
    jb.keyValue("type", e.type);
    jb.keyValue("source", e.source);
    jb.keyValue("detail", e.detail);
    if (e.item_id.empty()) jb.keyNull("item_id");
    else jb.keyValue("item_id", e.item_id);
    jb.keyValue("delta_g", static_cast<double>(e.delta_g), 2);
    jb.keyValue("delta_qty", static_cast<int>(e.delta_qty));
    jb.endObject();
    std::string line = jb.str();
    line.push_back('\n');
    return line;
}
}  // namespace

bool StorageManager::rewriteEventsFile() {
    return fs_.writeStreamAtomic(EVENTS_PATH, [this](const IFileStore::StreamSink& sink) -> bool {
        for (const auto& e : events_) {
            std::string line = serializeEventLine(e);
            if (!sink(line.data(), line.size())) return false;
        }
        return true;
    });
}

bool StorageManager::appendEvent(const EventRecord& evt) {
    EventRecord copy = evt;
    if (copy.id.empty()) {
        char buf[24];
        std::snprintf(buf, sizeof(buf), "evt-%05lu", static_cast<unsigned long>(next_event_seq_++));
        copy.id = buf;
    }
    events_.push_back(std::move(copy));
    if (events_.size() > storage_limits::MAX_EVENTS) {
        size_t drop = events_.size() - storage_limits::MAX_EVENTS;
        events_.erase(events_.begin(), events_.begin() + static_cast<ptrdiff_t>(drop));
        return rewriteEventsFile();
    }
    if (fs_.exists(EVENTS_PATH)) {
        std::string line = serializeEventLine(events_.back());
        return fs_.appendText(EVENTS_PATH, line);
    }
    return rewriteEventsFile();
}

bool StorageManager::loadCaptures() {
    captures_.clear();
    std::string raw;
    if (fs_.exists(CAPTURES_IDX_PATH) && fs_.readText(CAPTURES_IDX_PATH, raw)) {
        json::Value root;
        if (json::parse(raw, root) && root.isObject()) {
            const auto* arr = root.get("captures");
            if (arr && arr->isArray()) {
                for (const auto& el : arr->arr_val) {
                    if (!el.isObject()) continue;
                    CaptureRecord c;
                    c.id = el.getString("id", "");
                    c.drawer_id = el.getString("drawer_id", DEFAULT_DRAWER_ID);
                    c.path = el.getString("path", "");
                    c.size_bytes = static_cast<uint32_t>(std::max<int64_t>(0, el.getInt("size_bytes", 0)));
                    c.trigger = el.getString("trigger", "");
                    c.ts = static_cast<uint64_t>(el.getInt("ts", 0));
                    if (!c.id.empty() && !c.path.empty() && fs_.exists(c.path)) {
                        captures_.push_back(std::move(c));
                    }
                }
            }
            return true;
        }
        recovered_corruption_ = true;
    }
    return saveCaptures();
}

bool StorageManager::saveCaptures() {
    json::Builder jb(512);
    jb.beginObject();
    jb.keyValue("schema_version", 1);
    jb.key("captures");
    jb.beginArray();
    for (const auto& c : captures_) {
        jb.beginObject();
        jb.keyValue("id", c.id);
        jb.keyValue("drawer_id", c.drawer_id);
        jb.keyValue("path", c.path);
        jb.keyValue("size_bytes", c.size_bytes);
        jb.keyValue("trigger", c.trigger);
        jb.keyValue("ts", c.ts);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return fs_.writeTextAtomic(CAPTURES_IDX_PATH, jb.str());
}

const CaptureRecord* StorageManager::findCapture(const std::string& id) const {
    for (const auto& c : captures_) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

const CaptureRecord* StorageManager::latestCapture() const {
    return captures_.empty() ? nullptr : &captures_.back();
}

bool StorageManager::storeCaptureImage(const std::string& drawer_id,
                                       const std::string& capture_id,
                                       const std::string& trigger,
                                       uint64_t ts,
                                       const uint8_t* jpeg_data,
                                       size_t jpeg_len,
                                       CaptureRecord& out_record,
                                       std::string* err) {
    if (!isValidItemIdSafe(capture_id)) {
        if (err) *err = "Invalid capture_id";
        return false;
    }
    if (jpeg_len == 0 || jpeg_len > storage_limits::MAX_CAPTURE_BYTES) {
        if (err) *err = "Capture JPEG size out of bounds";
        return false;
    }
    if (!crypto::isValidJpegBuffer(jpeg_data, jpeg_len)) {
        if (err) *err = "Invalid JPEG framing (missing SOI/EOI)";
        return false;
    }

    // Evict oldest captures before writing if at quota (prevents flash exhaustion).
    while (captures_.size() >= storage_limits::MAX_CAPTURES) {
        if (fs_.exists(captures_.front().path)) {
            fs_.removeFile(captures_.front().path);
        }
        captures_.erase(captures_.begin());
    }

    std::string path = "/images/captures/" + capture_id + ".jpg";
    if (!fs_.writeBinaryAtomic(path, jpeg_data, jpeg_len)) {
        if (err) *err = "Storage write failed (flash full or unavailable)";
        return false;
    }

    CaptureRecord rec;
    rec.id = capture_id;
    rec.drawer_id = drawer_id;
    rec.path = path;
    rec.size_bytes = static_cast<uint32_t>(jpeg_len);
    rec.trigger = trigger;
    rec.ts = ts;
    captures_.push_back(rec);
    saveCaptures();

    if (auto* d = findDrawer(drawer_id)) {
        d->last_capture_id = capture_id;
        d->last_activity_ts = ts;
        d->updated_at = ts;
        saveDrawers();
    }

    out_record = rec;
    return true;
}

bool StorageManager::readCaptureImage(const std::string& capture_id, std::vector<uint8_t>& out_jpeg) const {
    const auto* c = findCapture(capture_id);
    if (!c) return false;
    return fs_.readBinary(c->path, out_jpeg);
}

bool StorageManager::storeReferenceImage(const std::string& item_id,
                                         const uint8_t* jpeg_data,
                                         size_t jpeg_len,
                                         std::string& out_path,
                                         std::string* err) {
    if (!isValidItemIdSafe(item_id)) {
        if (err) *err = "Invalid item id";
        return false;
    }
    auto* item = findItem(item_id);
    if (!item) {
        if (err) *err = "Item not found";
        return false;
    }
    if (jpeg_len == 0 || jpeg_len > storage_limits::MAX_REF_BYTES) {
        if (err) *err = "Reference image exceeds 25 KB limit";
        return false;
    }
    if (!crypto::isValidJpegBuffer(jpeg_data, jpeg_len)) {
        if (err) *err = "Invalid JPEG image";
        return false;
    }
    out_path = "/images/refs/ref_" + item_id + ".jpg";
    if (!fs_.writeBinaryAtomic(out_path, jpeg_data, jpeg_len)) {
        if (err) *err = "Failed to persist reference image";
        return false;
    }
    item->ref_image_path = out_path;
    saveItems();
    return true;
}

bool StorageManager::readFileBinary(const std::string& path, std::vector<uint8_t>& out) const {
    return fs_.readBinary(path, out);
}

bool StorageManager::loadRecognitions() {
    recognitions_.clear();
    std::string raw;
    if (fs_.exists(RECOGNITION_PATH) && fs_.readText(RECOGNITION_PATH, raw)) {
        json::Value root;
        if (json::parse(raw, root) && root.isObject()) {
            const auto* arr = root.get("history");
            if (arr && arr->isArray()) {
                for (const auto& el : arr->arr_val) {
                    if (!el.isObject()) continue;
                    RecognitionRecord r;
                    r.id = el.getString("id", "");
                    r.capture_id = el.getString("capture_id", "");
                    r.drawer_id = el.getString("drawer_id", DEFAULT_DRAWER_ID);
                    r.status = el.getString("status", "needs_verification");
                    r.predicted_category = el.getString("predicted_category", "Unknown");
                    r.predicted_item_id = el.getString("predicted_item_id", "");
                    r.confidence = static_cast<float>(el.getDouble("confidence", 0.0));
                    r.engine = el.getString("engine", "local_descriptor");
                    r.external_cv_available = el.getBool("external_cv_available", false);
                    r.verified_by_user = el.getBool("verified_by_user", false);
                    r.ts = static_cast<uint64_t>(el.getInt("ts", 0));
                    if (!r.id.empty()) recognitions_.push_back(std::move(r));
                }
            }
            return true;
        }
        recovered_corruption_ = true;
    }
    return saveRecognitions();
}

bool StorageManager::saveRecognitions() {
    json::Builder jb(768);
    jb.beginObject();
    jb.keyValue("schema_version", 1);
    jb.key("history");
    jb.beginArray();
    for (const auto& r : recognitions_) {
        jb.beginObject();
        jb.keyValue("id", r.id);
        jb.keyValue("capture_id", r.capture_id);
        jb.keyValue("drawer_id", r.drawer_id);
        jb.keyValue("status", r.status);
        jb.keyValue("predicted_category", r.predicted_category);
        if (r.predicted_item_id.empty()) jb.keyNull("predicted_item_id");
        else jb.keyValue("predicted_item_id", r.predicted_item_id);
        jb.keyValue("confidence", static_cast<double>(r.confidence), 2);
        jb.keyValue("engine", r.engine);
        jb.keyValue("external_cv_available", r.external_cv_available);
        jb.keyValue("verified_by_user", r.verified_by_user);
        jb.keyValue("ts", r.ts);
        jb.endObject();
    }
    jb.endArray();
    jb.endObject();
    return fs_.writeTextAtomic(RECOGNITION_PATH, jb.str());
}

RecognitionRecord* StorageManager::findRecognition(const std::string& id) {
    for (auto& r : recognitions_) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

bool StorageManager::appendRecognition(const RecognitionRecord& rec) {
    recognitions_.push_back(rec);
    if (recognitions_.size() > storage_limits::MAX_RECOGNITIONS) {
        size_t drop = recognitions_.size() - storage_limits::MAX_RECOGNITIONS;
        recognitions_.erase(recognitions_.begin(), recognitions_.begin() + static_cast<ptrdiff_t>(drop));
    }
    return saveRecognitions();
}

std::string StorageManager::exportBackupJson(uint64_t exported_at) const {
    json::Builder jb(2048);
    jb.beginObject();
    jb.keyValue("schema_version", 1);
    jb.keyValue("exported_at", exported_at);

    // Non-secret settings snapshot
    jb.rawKeyValue("settings", cfg_.toSafeJson());

    // Drawers
    jb.key("drawers");
    jb.beginArray();
    for (const auto& d : drawers_) {
        jb.beginObject();
        jb.keyValue("id", d.id);
        jb.keyValue("name", d.name);
        if (d.active_item_id.empty()) jb.keyNull("active_item_id");
        else jb.keyValue("active_item_id", d.active_item_id);
        jb.keyValue("empty_container_g", static_cast<double>(d.empty_container_g), 2);
        jb.endObject();
    }
    jb.endArray();

    // Items
    jb.key("items");
    jb.beginArray();
    for (const auto& it : items_) {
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
        jb.keyValue("confidence", static_cast<double>(it.confidence), 2);
        jb.keyValue("source", it.source);
        jb.keyValue("needs_verification", it.needs_verification);
        jb.keyValue("updated_at", it.updated_at);
        jb.endObject();
    }
    jb.endArray();

    jb.endObject();
    return jb.take();
}

bool StorageManager::importRestoreJson(const std::string& body, std::string& err) {
    json::Value root;
    if (!json::parse(body, root, &err) || !root.isObject()) {
        if (err.empty()) err = "Invalid backup JSON";
        return false;
    }
    if (root.getInt("schema_version", 0) != 1) {
        err = "Unsupported backup schema_version";
        return false;
    }
    const auto* d_arr = root.get("drawers");
    const auto* i_arr = root.get("items");
    if (!d_arr || !d_arr->isArray() || !i_arr || !i_arr->isArray()) {
        err = "Backup missing drawers or items array";
        return false;
    }

    std::vector<DrawerRecord> new_drawers;
    for (const auto& el : d_arr->arr_val) {
        if (!el.isObject()) { err = "Malformed drawer entry"; return false; }
        DrawerRecord d;
        d.id = el.getString("id", "");
        d.name = el.getString("name", "");
        d.active_item_id = el.getString("active_item_id", "");
        d.empty_container_g = static_cast<float>(std::max(0.0, el.getDouble("empty_container_g", 0.0)));
        if (d.id.empty() || d.name.empty()) { err = "Drawer missing id or name"; return false; }
        new_drawers.push_back(std::move(d));
    }
    if (new_drawers.empty()) {
        err = "Backup must contain at least one drawer";
        return false;
    }

    std::vector<ItemRecord> new_items;
    for (const auto& el : i_arr->arr_val) {
        if (!el.isObject()) { err = "Malformed item entry"; return false; }
        ItemRecord it;
        it.id = el.getString("id", "");
        it.drawer_id = el.getString("drawer_id", DEFAULT_DRAWER_ID);
        it.name = el.getString("name", "");
        it.category = el.getString("category", "Miscellaneous");
        if (!isValidItemIdSafe(it.id) || it.name.empty() || !isValidCategory(it.category)) {
            err = "Invalid item entry in backup";
            return false;
        }
        it.description = el.getString("description", "");
        it.quantity = static_cast<int32_t>(std::max<int64_t>(0, el.getInt("quantity", 0)));
        it.unit_weight_g = static_cast<float>(std::max(0.0, el.getDouble("unit_weight_g", 0.0)));
        it.measured_weight_g = static_cast<float>(std::max(0.0, el.getDouble("measured_weight_g", 0.0)));
        it.min_threshold = static_cast<int32_t>(std::max<int64_t>(0, el.getInt("min_threshold", 0)));
        it.confidence = static_cast<float>(clampVal(el.getDouble("confidence", 0.0), 0.0, 1.0));
        it.source = el.getString("source", "user_verified");
        it.needs_verification = el.getBool("needs_verification", false);
        it.updated_at = static_cast<uint64_t>(el.getInt("updated_at", 0));
        new_items.push_back(std::move(it));
        if (new_items.size() >= storage_limits::MAX_ITEMS) break;
    }

    if (const auto* s = root.get("settings")) {
        if (s->isObject()) {
            // Apply non-network settings only so restore never locks out connectivity.
            if (const auto* cal = s->get("calibration")) {
                if (cal->isObject() && cal->getDouble("calibration_factor", 0.0) > 0.01) {
                    cfg_.config().sensor.calibration_factor = static_cast<float>(cal->getDouble("calibration_factor"));
                    cfg_.config().sensor.tare_offset = static_cast<int32_t>(cal->getInt("tare_offset", 0));
                    cfg_.config().sensor.calibrated = cal->getBool("calibrated", false);
                    cfg_.saveCalibrationToNvs();
                }
            }
        }
    }

    drawers_ = std::move(new_drawers);
    items_ = std::move(new_items);
    saveDrawers();
    saveItems();
    return true;
}

}  // namespace dargy
