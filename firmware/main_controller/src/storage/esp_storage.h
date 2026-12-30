#pragma once

#include "../config/config_manager.h"

namespace dargy {

#ifdef ARDUINO

class EspKeyValueStore : public IKeyValueStore {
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
};

class EspLittleFsStore : public IFileStore {
public:
    bool mount(bool format_on_fail = true);
    bool isMounted() const { return mounted_; }

    bool exists(const std::string& path) override;
    bool readText(const std::string& path, std::string& out) override;
    bool writeTextAtomic(const std::string& path, const std::string& content) override;
    bool writeBinaryAtomic(const std::string& path, const uint8_t* data, size_t len) override;
    bool appendText(const std::string& path, const std::string& content) override;
    bool writeStreamAtomic(const std::string& path,
                           const std::function<bool(const StreamSink&)>& producer) override;
    bool readBinary(const std::string& path, std::vector<uint8_t>& out) override;
    bool removeFile(const std::string& path) override;
    bool ensureDir(const std::string& dir) override;
    uint64_t totalBytes() override;
    uint64_t usedBytes() override;
    void cleanupTempFiles(const std::string& root_dir) override;

private:
    bool mounted_ = false;
};

#else

// Host filesystem implementation under a root sandbox directory for unit/integration tests
class HostFileStore : public IFileStore {
public:
    explicit HostFileStore(std::string root_dir);

    bool exists(const std::string& path) override;
    bool readText(const std::string& path, std::string& out) override;
    bool writeTextAtomic(const std::string& path, const std::string& content) override;
    bool writeBinaryAtomic(const std::string& path, const uint8_t* data, size_t len) override;
    bool appendText(const std::string& path, const std::string& content) override;
    bool writeStreamAtomic(const std::string& path,
                           const std::function<bool(const StreamSink&)>& producer) override;
    bool readBinary(const std::string& path, std::vector<uint8_t>& out) override;
    bool removeFile(const std::string& path) override;
    bool ensureDir(const std::string& dir) override;
    uint64_t totalBytes() override;
    uint64_t usedBytes() override;
    void cleanupTempFiles(const std::string& root_dir) override;

    void setSimulatedQuotaBytes(uint64_t quota) { quota_bytes_ = quota; }

private:
    std::string root_;
    uint64_t quota_bytes_ = 1179648ULL;  // ~1.125 MB matching LittleFS partition
    std::string mapPath(const std::string& virtual_path) const;
};

#endif

}  // namespace dargy
