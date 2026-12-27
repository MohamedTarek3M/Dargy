#pragma once

#include "../config/board_config.h"
#include "../config/config_manager.h"
#include "../inventory/inventory_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace dargy {

class StorageManager {
public:
    StorageManager(IFileStore& fs, ConfigManager& cfg);

    bool init();

    bool isHealthy() const { return healthy_; }
    bool recoveredFromCorruption() const { return recovered_corruption_; }
    uint64_t totalBytes() const { return fs_.totalBytes(); }
    uint64_t usedBytes() const { return fs_.usedBytes(); }

    // Drawers
    std::vector<DrawerRecord>& drawers() { return drawers_; }
    const std::vector<DrawerRecord>& drawers() const { return drawers_; }
    DrawerRecord* findDrawer(const std::string& id);
    const DrawerRecord* findDrawer(const std::string& id) const;
    bool saveDrawers();

    // Items
    std::vector<ItemRecord>& items() { return items_; }
    const std::vector<ItemRecord>& items() const { return items_; }
    ItemRecord* findItem(const std::string& id);
    const ItemRecord* findItem(const std::string& id) const;
    bool upsertItem(const ItemRecord& item, std::string* err = nullptr);
    bool deleteItem(const std::string& id);
    bool saveItems();

    // Events (bounded ring buffer)
    const std::vector<EventRecord>& events() const { return events_; }
    bool appendEvent(const EventRecord& evt);

    // Captures (bounded ring buffer + LittleFS image cleanup)
    const std::vector<CaptureRecord>& captures() const { return captures_; }
    const CaptureRecord* findCapture(const std::string& id) const;
    const CaptureRecord* latestCapture() const;
    bool storeCaptureImage(const std::string& drawer_id,
                           const std::string& capture_id,
                           const std::string& trigger,
                           uint64_t ts,
                           const uint8_t* jpeg_data,
                           size_t jpeg_len,
                           CaptureRecord& out_record,
                           std::string* err = nullptr);
    bool readCaptureImage(const std::string& capture_id, std::vector<uint8_t>& out_jpeg) const;

    // Reference images
    bool storeReferenceImage(const std::string& item_id,
                             const uint8_t* jpeg_data,
                             size_t jpeg_len,
                             std::string& out_path,
                             std::string* err = nullptr);
    bool readFileBinary(const std::string& path, std::vector<uint8_t>& out) const;

    // Recognition history
    const std::vector<RecognitionRecord>& recognitions() const { return recognitions_; }
    RecognitionRecord* findRecognition(const std::string& id);
    bool appendRecognition(const RecognitionRecord& rec);
    bool saveRecognitions();

    // Backup / Restore (non-secret JSON)
    std::string exportBackupJson(uint64_t exported_at) const;
    bool importRestoreJson(const std::string& body, std::string& err);

private:
    IFileStore& fs_;
    ConfigManager& cfg_;
    bool healthy_ = false;
    bool recovered_corruption_ = false;
    uint32_t next_event_seq_ = 1;

    std::vector<DrawerRecord> drawers_;
    std::vector<ItemRecord> items_;
    std::vector<EventRecord> events_;
    std::vector<CaptureRecord> captures_;
    std::vector<RecognitionRecord> recognitions_;

    bool loadDrawers();
    bool loadItems();
    bool loadEvents();
    bool loadCaptures();
    bool loadRecognitions();
    bool saveCaptures();
    bool rewriteEventsFile();
};

}  // namespace dargy
