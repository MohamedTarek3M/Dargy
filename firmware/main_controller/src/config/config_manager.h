#pragma once

#include "app_config.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace dargy {

class IKeyValueStore {
public:
    virtual ~IKeyValueStore() = default;
    virtual bool putString(const std::string& ns, const std::string& key, const std::string& value) = 0;
    virtual std::string getString(const std::string& ns, const std::string& key, const std::string& fallback = "") = 0;
    virtual bool putFloat(const std::string& ns, const std::string& key, float value) = 0;
    virtual float getFloat(const std::string& ns, const std::string& key, float fallback = 0.0f) = 0;
    virtual bool putInt32(const std::string& ns, const std::string& key, int32_t value) = 0;
    virtual int32_t getInt32(const std::string& ns, const std::string& key, int32_t fallback = 0) = 0;
    virtual bool putUInt64(const std::string& ns, const std::string& key, uint64_t value) = 0;
    virtual uint64_t getUInt64(const std::string& ns, const std::string& key, uint64_t fallback = 0) = 0;
    virtual bool putBool(const std::string& ns, const std::string& key, bool value) = 0;
    virtual bool getBool(const std::string& ns, const std::string& key, bool fallback = false) = 0;
};

// In-memory store for native C++ unit/integration tests
class MemoryKeyValueStore : public IKeyValueStore {
public:
    bool putString(const std::string& ns, const std::string& key, const std::string& value) override;
    std::string getString(const std::string& ns, const std::string& key, const std::string& fallback = "") override;
    bool putFloat(const std::string& ns, const std::string& key, float value) override;
    float getFloat(const std::string& ns, const std::string& key, float fallback = 0.0f) override;
    bool putInt32(const std::string& ns, const std::string& key, int32_t value) override;
    int32_t getInt32(const std::string& ns, const std::string& key, int32_t fallback = 0) override;
    bool putUInt64(const std::string& ns, const std::string& key, uint64_t value) override;
    uint64_t getUInt64(const std::string& ns, const std::string& key, uint64_t fallback = 0) override;
    bool putBool(const std::string& ns, const std::string& key, bool value) override;
    bool getBool(const std::string& ns, const std::string& key, bool fallback = false) override;

private:
    std::map<std::string, std::string> strings_;
    std::map<std::string, float> floats_;
    std::map<std::string, int32_t> ints_;
    std::map<std::string, uint64_t> u64s_;
    std::map<std::string, bool> bools_;
};

class IFileStore {
public:
    virtual ~IFileStore() = default;
    virtual bool exists(const std::string& path) = 0;
    virtual bool readText(const std::string& path, std::string& out) = 0;
    virtual bool writeTextAtomic(const std::string& path, const std::string& content) = 0;
    virtual bool writeBinaryAtomic(const std::string& path, const uint8_t* data, size_t len) = 0;
    virtual bool readBinary(const std::string& path, std::vector<uint8_t>& out) = 0;
    virtual bool removeFile(const std::string& path) = 0;
    virtual bool ensureDir(const std::string& dir) = 0;
    virtual uint64_t totalBytes() = 0;
    virtual uint64_t usedBytes() = 0;
    virtual void cleanupTempFiles(const std::string& root_dir) = 0;

    virtual bool appendText(const std::string& path, const std::string& content) {
        std::string existing;
        readText(path, existing);
        existing += content;
        return writeTextAtomic(path, existing);
    }

    using StreamSink = std::function<bool(const char* data, size_t len)>;
    virtual bool writeStreamAtomic(const std::string& path,
                                   const std::function<bool(const StreamSink&)>& producer) {
        std::string buf;
        StreamSink sink = [&buf](const char* data, size_t len) -> bool {
            buf.append(data, len);
            return true;
        };
        if (!producer(sink)) return false;
        return writeTextAtomic(path, buf);
    }
};

class ConfigManager {
public:
    ConfigManager(IKeyValueStore& kv, IFileStore& fs);

    bool load();
    bool saveSettingsJson();
    bool saveNetworkToNvs();
    bool saveCalibrationToNvs();
    bool saveAuthToNvs();

    AppConfig& config() { return cfg_; }
    const AppConfig& config() const { return cfg_; }

    // Safe non-secret JSON snapshot for GET /api/settings (masks passwords/tokens)
    std::string toSafeJson() const;

    // Validate & apply partial settings payload from PUT /api/settings
    bool applySettingsPatchJson(const std::string& body, std::string& error_msg, bool& wifi_changed);

    // Auth helpers
    bool verifyDashboardToken(const std::string& raw_token) const;
    bool verifyCameraCredentials(const std::string& device_id, const std::string& raw_token) const;
    void setDashboardPin(const std::string& raw_pin_or_empty);

private:
    IKeyValueStore& kv_;
    IFileStore& fs_;
    AppConfig cfg_;

    void ensureProvisionedCamToken();
};

}  // namespace dargy
