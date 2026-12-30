#include "esp_storage.h"

#ifdef ARDUINO

#include <LittleFS.h>
#include <Preferences.h>

namespace dargy {

bool EspKeyValueStore::putString(const std::string& ns, const std::string& key, const std::string& value) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), false)) return false;
    size_t n = prefs.putString(key.c_str(), value.c_str());
    prefs.end();
    return value.empty() ? true : (n > 0);
}

std::string EspKeyValueStore::getString(const std::string& ns, const std::string& key, const std::string& fallback) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), true)) return fallback;
    String v = prefs.getString(key.c_str(), fallback.c_str());
    prefs.end();
    return std::string(v.c_str());
}

bool EspKeyValueStore::putFloat(const std::string& ns, const std::string& key, float value) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), false)) return false;
    size_t n = prefs.putFloat(key.c_str(), value);
    prefs.end();
    return n > 0;
}

float EspKeyValueStore::getFloat(const std::string& ns, const std::string& key, float fallback) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), true)) return fallback;
    float v = prefs.getFloat(key.c_str(), fallback);
    prefs.end();
    return v;
}

bool EspKeyValueStore::putInt32(const std::string& ns, const std::string& key, int32_t value) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), false)) return false;
    size_t n = prefs.putInt(key.c_str(), value);
    prefs.end();
    return n > 0;
}

int32_t EspKeyValueStore::getInt32(const std::string& ns, const std::string& key, int32_t fallback) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), true)) return fallback;
    int32_t v = prefs.getInt(key.c_str(), fallback);
    prefs.end();
    return v;
}

bool EspKeyValueStore::putUInt64(const std::string& ns, const std::string& key, uint64_t value) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), false)) return false;
    size_t n = prefs.putULong64(key.c_str(), value);
    prefs.end();
    return n > 0;
}

uint64_t EspKeyValueStore::getUInt64(const std::string& ns, const std::string& key, uint64_t fallback) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), true)) return fallback;
    uint64_t v = prefs.getULong64(key.c_str(), fallback);
    prefs.end();
    return v;
}

bool EspKeyValueStore::putBool(const std::string& ns, const std::string& key, bool value) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), false)) return false;
    size_t n = prefs.putBool(key.c_str(), value);
    prefs.end();
    return n > 0;
}

bool EspKeyValueStore::getBool(const std::string& ns, const std::string& key, bool fallback) {
    Preferences prefs;
    if (!prefs.begin(ns.c_str(), true)) return fallback;
    bool v = prefs.getBool(key.c_str(), fallback);
    prefs.end();
    return v;
}

bool EspLittleFsStore::mount(bool format_on_fail) {
    mounted_ = LittleFS.begin(format_on_fail);
    return mounted_;
}

bool EspLittleFsStore::exists(const std::string& path) {
    return mounted_ && LittleFS.exists(path.c_str());
}

bool EspLittleFsStore::readText(const std::string& path, std::string& out) {
    if (!mounted_) return false;
    File f = LittleFS.open(path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) return false;
    size_t sz = f.size();
    out.resize(sz);
    size_t read_n = f.readBytes(&out[0], sz);
    f.close();
    if (read_n != sz) {
        out.clear();
        return false;
    }
    return true;
}

bool EspLittleFsStore::writeTextAtomic(const std::string& path, const std::string& content) {
    return writeBinaryAtomic(path, reinterpret_cast<const uint8_t*>(content.data()), content.size());
}

bool EspLittleFsStore::writeBinaryAtomic(const std::string& path, const uint8_t* data, size_t len) {
    if (!mounted_) return false;
    if (len > 0 && !data) return false;
    uint64_t free_bytes = totalBytes() > usedBytes() ? (totalBytes() - usedBytes()) : 0;
    if (len + 4096 > free_bytes && !exists(path)) {
        return false;
    }

    std::string tmp_path = path + ".tmp";
    File f = LittleFS.open(tmp_path.c_str(), FILE_WRITE);
    if (!f) return false;
    size_t written = len ? f.write(data, len) : 0;
    f.flush();
    f.close();

    if (written != len) {
        LittleFS.remove(tmp_path.c_str());
        return false;
    }
    if (LittleFS.exists(path.c_str())) {
        LittleFS.remove(path.c_str());
    }
    if (!LittleFS.rename(tmp_path.c_str(), path.c_str())) {
        LittleFS.remove(tmp_path.c_str());
        return false;
    }
    return true;
}

bool EspLittleFsStore::appendText(const std::string& path, const std::string& content) {
    if (!mounted_) return false;
    if (content.empty()) return true;
    uint64_t free_bytes = totalBytes() > usedBytes() ? (totalBytes() - usedBytes()) : 0;
    if (content.size() + 4096 > free_bytes) {
        return false;
    }
    File f = LittleFS.open(path.c_str(), FILE_APPEND);
    if (!f) return false;
    size_t written = f.write(reinterpret_cast<const uint8_t*>(content.data()), content.size());
    f.flush();
    f.close();
    return written == content.size();
}

bool EspLittleFsStore::writeStreamAtomic(const std::string& path,
                                         const std::function<bool(const StreamSink&)>& producer) {
    if (!mounted_) return false;
    std::string tmp_path = path + ".tmp";
    File f = LittleFS.open(tmp_path.c_str(), FILE_WRITE);
    if (!f) return false;

    bool ok = true;
    StreamSink sink = [&f, &ok](const char* data, size_t len) -> bool {
        if (!ok) return false;
        if (len == 0) return true;
        size_t written = f.write(reinterpret_cast<const uint8_t*>(data), len);
        if (written != len) {
            ok = false;
            return false;
        }
        return true;
    };

    if (!producer(sink) || !ok) {
        f.close();
        LittleFS.remove(tmp_path.c_str());
        return false;
    }

    f.flush();
    f.close();
    if (LittleFS.exists(path.c_str())) {
        LittleFS.remove(path.c_str());
    }
    if (!LittleFS.rename(tmp_path.c_str(), path.c_str())) {
        LittleFS.remove(tmp_path.c_str());
        return false;
    }
    return true;
}

bool EspLittleFsStore::readBinary(const std::string& path, std::vector<uint8_t>& out) {
    if (!mounted_) return false;
    File f = LittleFS.open(path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) return false;
    size_t sz = f.size();
    out.resize(sz);
    size_t read_n = sz ? f.read(out.data(), sz) : 0;
    f.close();
    if (read_n != sz) {
        out.clear();
        return false;
    }
    return true;
}

bool EspLittleFsStore::removeFile(const std::string& path) {
    return mounted_ && LittleFS.remove(path.c_str());
}

bool EspLittleFsStore::ensureDir(const std::string& dir) {
    if (!mounted_) return false;
    if (LittleFS.exists(dir.c_str())) return true;
    return LittleFS.mkdir(dir.c_str());
}

uint64_t EspLittleFsStore::totalBytes() {
    return mounted_ ? static_cast<uint64_t>(LittleFS.totalBytes()) : 0;
}

uint64_t EspLittleFsStore::usedBytes() {
    return mounted_ ? static_cast<uint64_t>(LittleFS.usedBytes()) : 0;
}

void EspLittleFsStore::cleanupTempFiles(const std::string& root_dir) {
    if (!mounted_) return;
    File dir = LittleFS.open(root_dir.c_str());
    if (!dir || !dir.isDirectory()) return;
    File entry = dir.openNextFile();
    while (entry) {
        std::string name = entry.path();
        bool is_dir = entry.isDirectory();
        entry.close();
        if (is_dir) {
            cleanupTempFiles(name);
        } else if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0) {
            LittleFS.remove(name.c_str());
        }
        entry = dir.openNextFile();
    }
}

}  // namespace dargy

#else

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace dargy {

HostFileStore::HostFileStore(std::string root_dir) : root_(std::move(root_dir)) {
    fs::create_directories(root_);
}

std::string HostFileStore::mapPath(const std::string& virtual_path) const {
    std::string rel = virtual_path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    return (fs::path(root_) / rel).string();
}

bool HostFileStore::exists(const std::string& path) {
    return fs::exists(mapPath(path));
}

bool HostFileStore::readText(const std::string& path, std::string& out) {
    std::ifstream ifs(mapPath(path), std::ios::binary);
    if (!ifs) return false;
    out.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return true;
}

bool HostFileStore::writeTextAtomic(const std::string& path, const std::string& content) {
    return writeBinaryAtomic(path, reinterpret_cast<const uint8_t*>(content.data()), content.size());
}

bool HostFileStore::writeBinaryAtomic(const std::string& path, const uint8_t* data, size_t len) {
    uint64_t cur_used = usedBytes();
    if (cur_used + len > quota_bytes_ && !exists(path)) {
        return false;
    }
    std::string dst = mapPath(path);
    fs::create_directories(fs::path(dst).parent_path());
    std::string tmp = dst + ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        if (len > 0) {
            ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            fs::remove(tmp);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(dst, ec);
        ec.clear();
        fs::rename(tmp, dst, ec);
    }
    return !ec;
}

bool HostFileStore::appendText(const std::string& path, const std::string& content) {
    if (content.empty()) return true;
    if (usedBytes() + content.size() > quota_bytes_) {
        return false;
    }
    std::string dst = mapPath(path);
    fs::create_directories(fs::path(dst).parent_path());
    std::ofstream ofs(dst, std::ios::binary | std::ios::app);
    if (!ofs) return false;
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    ofs.flush();
    return ofs.good();
}

bool HostFileStore::writeStreamAtomic(const std::string& path,
                                      const std::function<bool(const StreamSink&)>& producer) {
    std::string dst = mapPath(path);
    fs::create_directories(fs::path(dst).parent_path());
    std::string tmp = dst + ".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        bool ok = true;
        StreamSink sink = [&ofs, &ok](const char* data, size_t len) -> bool {
            if (!ok) return false;
            if (len == 0) return true;
            ofs.write(data, static_cast<std::streamsize>(len));
            if (!ofs.good()) {
                ok = false;
                return false;
            }
            return true;
        };
        if (!producer(sink) || !ok) {
            ofs.close();
            fs::remove(tmp);
            return false;
        }
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            fs::remove(tmp);
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp, dst, ec);
    if (ec) {
        fs::remove(dst, ec);
        ec.clear();
        fs::rename(tmp, dst, ec);
    }
    return !ec;
}

bool HostFileStore::readBinary(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream ifs(mapPath(path), std::ios::binary);
    if (!ifs) return false;
    out.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return true;
}

bool HostFileStore::removeFile(const std::string& path) {
    std::error_code ec;
    return fs::remove(mapPath(path), ec);
}

bool HostFileStore::ensureDir(const std::string& dir) {
    std::error_code ec;
    fs::create_directories(mapPath(dir), ec);
    return !ec;
}

uint64_t HostFileStore::totalBytes() {
    return quota_bytes_;
}

uint64_t HostFileStore::usedBytes() {
    uint64_t total = 0;
    std::error_code ec;
    for (const auto& entry : fs::recursive_directory_iterator(root_, ec)) {
        if (entry.is_regular_file(ec)) {
            total += entry.file_size(ec);
        }
    }
    return total;
}

void HostFileStore::cleanupTempFiles(const std::string& root_dir) {
    std::string mapped = mapPath(root_dir);
    std::error_code ec;
    if (!fs::exists(mapped, ec)) return;
    for (const auto& entry : fs::recursive_directory_iterator(mapped, ec)) {
        if (entry.is_regular_file(ec) && entry.path().extension() == ".tmp") {
            fs::remove(entry.path(), ec);
        }
    }
}

}  // namespace dargy

#endif
