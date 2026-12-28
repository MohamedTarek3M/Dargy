#include "web_server_manager.h"

#ifdef ARDUINO

#include <LittleFS.h>
#include <Update.h>
#include <esp_task_wdt.h>
#include <cctype>
#include <cstdlib>

#include "../utils/mini_json.h"

namespace dargy {

namespace {

constexpr size_t MAIN_OTA_MAX_BYTES = 0x180000;  // 1.5 MB OTA partition (partitions.csv)
constexpr size_t CAM_OTA_MAX_BYTES  = 0x200000;  // 2.0 MB sanity ceiling for proxy
constexpr const char* CAM_OTA_BOUNDARY = "----DargyOtaProxy8f3a1c2b";

const char* COLLECTED_HEADERS[] = {
    "Authorization",
    "X-Dargy-Token",
    "X-Device-ID",
    "X-Device-Token",
    "X-Request-ID",
    "X-Drawer-ID",
    "X-Trigger",
    "X-Firmware-Size",
    "X-Target-IP",
    "Content-Type",
    "Content-Length"
};

constexpr const char* FALLBACK_HTML = R"rawliteral(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Dargy Setup</title>
<style>body{font-family:system-ui,sans-serif;background:#0f172a;color:#e2e8f0;margin:2rem;line-height:1.5}
.card{max-width:640px;background:#1e293b;border:1px solid #334155;border-radius:12px;padding:1.5rem}
code{background:#0f172a;padding:.2rem .4rem;border-radius:4px}</style></head>
<body><div class="card"><h1>Dargy ESP32 Backend Active</h1>
<p>The REST API is online, but LittleFS dashboard assets (<code>/www/index.html.gz</code>) are not uploaded yet.</p>
<p>Check <code>/api/health</code> or <code>/api/dashboard</code>, and upload the LittleFS filesystem image.</p>
</div></body></html>)rawliteral";

std::string methodToString(HTTPMethod m) {
    switch (m) {
        case HTTP_GET: return "GET";
        case HTTP_POST: return "POST";
        case HTTP_PUT: return "PUT";
        case HTTP_DELETE: return "DELETE";
        case HTTP_OPTIONS: return "OPTIONS";
        default: return "OTHER";
    }
}

std::string toLowerCopy(const String& s) {
    std::string out(s.c_str());
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

WebServerManager::WebServerManager(ApiRouter& router, uint16_t port)
    : router_(router), server_(port) {}

void WebServerManager::begin() {
    server_.collectHeaders(COLLECTED_HEADERS, sizeof(COLLECTED_HEADERS) / sizeof(COLLECTED_HEADERS[0]));

    // Streaming multipart upload endpoint for ESP32-CAM
    server_.on(
        "/api/camera/upload", HTTP_POST,
        [this]() {
            ++request_count_;
            if (upload_overflow_) {
                upload_buf_.clear();
                upload_overflow_ = false;
                server_.send(413, "application/json", "{\"ok\":false,\"error\":{\"code\":\"PAYLOAD_TOO_LARGE\",\"message\":\"Image exceeds 120 KB limit\"}}");
                return;
            }
            HttpRequest req = buildHttpRequest(upload_buf_.empty());
            if (!upload_buf_.empty()) {
                req.binary_body = std::move(upload_buf_);
                upload_buf_.clear();
            }
            sendHttpResponse(router_.handle(req));
        },
        [this]() { handleUploadChunk(storage_limits::MAX_CAPTURE_BYTES); });

    // Wireless self-OTA endpoint for Main ESP32 (streams straight into inactive OTA partition)
    server_.on(
        "/api/ota/main", HTTP_POST,
        [this]() { handleMainOtaDone(); },
        [this]() { handleMainOtaUpload(); });

    // Streaming wireless OTA proxy for ESP32-CAM (zero full-binary RAM buffering; keeps cam_token secret)
    server_.on(
        "/api/ota/camera", HTTP_POST,
        [this]() { handleCamOtaDone(); },
        [this]() { handleCamOtaUpload(); });

    server_.onNotFound([this]() { handleStaticOrNotFound(); });
    server_.begin();
}

std::string WebServerManager::extractDashboardToken() {
    if (server_.hasHeader("Authorization")) {
        std::string auth = toLowerCopy(server_.header("Authorization"));
        if (auth.size() > 7 && auth.compare(0, 7, "bearer ") == 0) {
            return std::string(server_.header("Authorization").c_str()).substr(7);
        }
    }
    if (server_.hasHeader("X-Dargy-Token")) {
        return std::string(server_.header("X-Dargy-Token").c_str());
    }
    return "";
}

void WebServerManager::sendOtaError(int status, const char* code, const std::string& message) {
    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("ok", false);
    jb.key("error");
    jb.beginObject();
    jb.keyValue("code", code);
    jb.keyValue("message", message);
    jb.endObject();
    jb.endObject();
    server_.sendHeader("Cache-Control", "no-store");
    server_.sendHeader("Connection", "close");
    server_.send(status, "application/json", jb.str().c_str());
}

void WebServerManager::handleMainOtaUpload() {
    HTTPUpload& upload = server_.upload();
    if (upload.status == UPLOAD_FILE_START) {
        ota_auth_ok_ = !ota_cb_.authorize_dashboard || ota_cb_.authorize_dashboard(extractDashboardToken());
        ota_header_checked_ = false;
        ota_started_ = false;
        ota_ok_ = false;
        ota_http_status_ = 400;
        ota_bytes_ = 0;
        ota_error_.clear();
        if (!ota_auth_ok_) {
            Serial.println("[OTA] Main update rejected: unauthorized");
            return;
        }
        if (server_.hasHeader("X-Firmware-Size")) {
            long declared = server_.header("X-Firmware-Size").toInt();
            if (declared > static_cast<long>(MAIN_OTA_MAX_BYTES)) {
                ota_http_status_ = 413;
                ota_error_ = "Firmware exceeds 1.5 MB OTA partition";
                return;
            }
        }
        Serial.printf("[OTA] Main update start: %s\n", upload.filename.c_str());
    } else if (upload.status == UPLOAD_FILE_WRITE && ota_auth_ok_ && ota_error_.empty()) {
        if (upload.currentSize == 0) return;
        if (!ota_header_checked_) {
            ota_header_checked_ = true;
            if (upload.buf[0] != 0xE9) {
                ota_error_ = "Invalid ESP32 firmware binary (missing 0xE9 header)";
                Serial.println("[OTA] " + String(ota_error_.c_str()));
                return;
            }
            esp_task_wdt_reset();
            if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
                ota_error_ = Update.errorString();
                Update.printError(Serial);
                return;
            }
            ota_started_ = true;
        }
        if (ota_bytes_ + upload.currentSize > MAIN_OTA_MAX_BYTES) {
            Update.abort();
            ota_started_ = false;
            ota_http_status_ = 413;
            ota_error_ = "Firmware exceeds 1.5 MB OTA partition";
            return;
        }
        esp_task_wdt_reset();
        if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            ota_error_ = Update.errorString();
            Update.printError(Serial);
            Update.abort();
            ota_started_ = false;
            return;
        }
        ota_bytes_ += upload.currentSize;
    } else if (upload.status == UPLOAD_FILE_END && ota_auth_ok_) {
        if (ota_error_.empty() && ota_started_ && ota_bytes_ > 0) {
            esp_task_wdt_reset();
            if (Update.end(true)) {
                ota_ok_ = true;
                Serial.printf("[OTA] Main update complete: %u bytes\n", static_cast<unsigned>(ota_bytes_));
            } else {
                ota_error_ = Update.errorString();
                Update.printError(Serial);
            }
        } else {
            if (ota_started_) Update.abort();
            if (ota_error_.empty()) ota_error_ = "Empty firmware upload";
        }
        ota_started_ = false;
    } else if (upload.status == UPLOAD_FILE_ABORTED && ota_auth_ok_) {
        if (ota_started_) {
            Update.abort();
            ota_started_ = false;
        }
        ota_error_ = "Upload aborted";
    }
}

void WebServerManager::handleMainOtaDone() {
    ++request_count_;
    if (!ota_auth_ok_) {
        sendOtaError(401, "UNAUTHORIZED", "Missing or invalid dashboard authorization token");
        return;
    }
    if (!ota_ok_) {
        sendOtaError(ota_http_status_, ota_http_status_ == 413 ? "PAYLOAD_TOO_LARGE" : "OTA_FAILED",
                     ota_error_.empty() ? "Main ESP32 OTA update failed" : ota_error_);
        return;
    }
    if (ota_cb_.log_event) {
        ota_cb_.log_event("ota_updated", "Main ESP32 firmware updated (" + std::to_string(ota_bytes_) + " B)");
    }
    json::Builder jb(192);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("target", "main");
    jb.keyValue("bytes", static_cast<uint64_t>(ota_bytes_));
    jb.keyValue("rebooting", true);
    jb.endObject();
    server_.sendHeader("Cache-Control", "no-store");
    server_.sendHeader("Connection", "close");
    server_.send(200, "application/json", jb.str().c_str());
    delay(500);
    ESP.restart();
}

void WebServerManager::resetCamOtaSocket() {
    if (cam_ota_client_.connected()) {
        cam_ota_client_.stop();
    }
    cam_ota_started_ = false;
}

void WebServerManager::handleCamOtaUpload() {
    HTTPUpload& upload = server_.upload();
    if (upload.status == UPLOAD_FILE_START) {
        resetCamOtaSocket();
        cam_ota_auth_ok_ = !ota_cb_.authorize_dashboard || ota_cb_.authorize_dashboard(extractDashboardToken());
        cam_ota_header_checked_ = false;
        cam_ota_ok_ = false;
        cam_ota_http_status_ = 400;
        cam_ota_expected_size_ = 0;
        cam_ota_bytes_ = 0;
        cam_ota_target_ip_.clear();
        cam_ota_tail_.clear();
        cam_ota_error_.clear();
        if (!cam_ota_auth_ok_) {
            Serial.println("[OTA] Camera proxy rejected: unauthorized");
            return;
        }
        if (server_.hasHeader("X-Target-IP") && !server_.header("X-Target-IP").isEmpty()) {
            cam_ota_target_ip_ = std::string(server_.header("X-Target-IP").c_str());
        } else if (server_.hasArg("cam_ip") && !server_.arg("cam_ip").isEmpty()) {
            cam_ota_target_ip_ = std::string(server_.arg("cam_ip").c_str());
        } else if (ota_cb_.get_cam_ip) {
            cam_ota_target_ip_ = ota_cb_.get_cam_ip();
        }
        if (cam_ota_target_ip_.empty()) {
            cam_ota_http_status_ = 503;
            cam_ota_error_ = "ESP32-CAM IP unknown (camera offline). Enter its IP manually.";
            return;
        }
        // Strip accidental scheme/path prefix if user typed http://x.x.x.x/
        if (cam_ota_target_ip_.rfind("http://", 0) == 0) cam_ota_target_ip_.erase(0, 7);
        size_t slash = cam_ota_target_ip_.find('/');
        if (slash != std::string::npos) cam_ota_target_ip_.resize(slash);

        std::string size_str;
        if (server_.hasHeader("X-Firmware-Size")) {
            size_str = std::string(server_.header("X-Firmware-Size").c_str());
        } else if (server_.hasArg("size")) {
            size_str = std::string(server_.arg("size").c_str());
        }
        unsigned long parsed_sz = std::strtoul(size_str.c_str(), nullptr, 10);
        if (parsed_sz == 0) {
            cam_ota_error_ = "Missing or invalid X-Firmware-Size header";
            return;
        }
        if (parsed_sz > CAM_OTA_MAX_BYTES) {
            cam_ota_http_status_ = 413;
            cam_ota_error_ = "Firmware exceeds 2 MB ESP32-CAM upload limit";
            return;
        }
        cam_ota_expected_size_ = static_cast<size_t>(parsed_sz);
        Serial.printf("[OTA] Camera proxy start -> %s (%lu B)\n", cam_ota_target_ip_.c_str(), parsed_sz);
    } else if (upload.status == UPLOAD_FILE_WRITE && cam_ota_auth_ok_ && cam_ota_error_.empty()) {
        if (upload.currentSize == 0) return;
        if (!cam_ota_header_checked_) {
            cam_ota_header_checked_ = true;
            if (upload.buf[0] != 0xE9) {
                cam_ota_error_ = "Invalid ESP32-CAM firmware binary (missing 0xE9 header)";
                return;
            }
            std::string head = std::string("--") + CAM_OTA_BOUNDARY + "\r\n" +
                               "Content-Disposition: form-data; name=\"firmware\"; filename=\"camera_controller.ino.bin\"\r\n" +
                               "Content-Type: application/octet-stream\r\n\r\n";
            cam_ota_tail_ = std::string("\r\n--") + CAM_OTA_BOUNDARY + "--\r\n";
            size_t total_len = head.size() + cam_ota_expected_size_ + cam_ota_tail_.size();

            esp_task_wdt_reset();
            if (!cam_ota_client_.connect(cam_ota_target_ip_.c_str(), 80, 4000)) {
                cam_ota_http_status_ = 502;
                cam_ota_error_ = "Could not connect to ESP32-CAM at " + cam_ota_target_ip_;
                return;
            }
            cam_ota_client_.setTimeout(15000);
            std::string req = "POST /update HTTP/1.1\r\n";
            req += "Host: " + cam_ota_target_ip_ + "\r\n";
            req += "Content-Type: multipart/form-data; boundary=" + std::string(CAM_OTA_BOUNDARY) + "\r\n";
            req += "Content-Length: " + std::to_string(total_len) + "\r\n";
            if (ota_cb_.get_cam_token) {
                std::string tok = ota_cb_.get_cam_token();
                if (!tok.empty()) req += "X-Device-Token: " + tok + "\r\n";
            }
            req += "Connection: close\r\n\r\n";
            req += head;
            if (cam_ota_client_.write(reinterpret_cast<const uint8_t*>(req.data()), req.size()) != req.size()) {
                resetCamOtaSocket();
                cam_ota_http_status_ = 502;
                cam_ota_error_ = "Failed sending OTA header to ESP32-CAM";
                return;
            }
            cam_ota_started_ = true;
        }
        if (cam_ota_bytes_ + upload.currentSize > cam_ota_expected_size_) {
            resetCamOtaSocket();
            cam_ota_error_ = "Upload exceeded declared X-Firmware-Size";
            return;
        }
        size_t sent = 0;
        uint32_t stall_start = millis();
        while (sent < upload.currentSize) {
            esp_task_wdt_reset();
            size_t n = cam_ota_client_.write(upload.buf + sent, upload.currentSize - sent);
            if (n == 0) {
                if (!cam_ota_client_.connected() || (millis() - stall_start) > 10000) {
                    resetCamOtaSocket();
                    cam_ota_http_status_ = 502;
                    cam_ota_error_ = "Connection to ESP32-CAM dropped during OTA transfer";
                    return;
                }
                delay(2);
                continue;
            }
            sent += n;
            stall_start = millis();
        }
        cam_ota_bytes_ += upload.currentSize;
    } else if (upload.status == UPLOAD_FILE_END && cam_ota_auth_ok_) {
        if (!cam_ota_error_.empty() || !cam_ota_started_) {
            resetCamOtaSocket();
            if (cam_ota_error_.empty()) cam_ota_error_ = "Empty firmware upload";
            return;
        }
        if (cam_ota_bytes_ != cam_ota_expected_size_) {
            resetCamOtaSocket();
            cam_ota_error_ = "Upload size mismatch";
            return;
        }
        cam_ota_client_.write(reinterpret_cast<const uint8_t*>(cam_ota_tail_.data()), cam_ota_tail_.size());
        cam_ota_client_.flush();

        // Wait up to 15s for ESP32-CAM to finish Update.end(true) and send HTTP status.
        std::string resp;
        uint32_t start = millis();
        while ((millis() - start) < 15000) {
            esp_task_wdt_reset();
            while (cam_ota_client_.available() && resp.size() < 1024) {
                resp += static_cast<char>(cam_ota_client_.read());
            }
            if (!cam_ota_client_.connected() && !cam_ota_client_.available()) break;
            if (resp.find("\r\n\r\n") != std::string::npos && !cam_ota_client_.available()) {
                delay(30);
                if (!cam_ota_client_.available()) break;
            }
            delay(10);
        }
        resetCamOtaSocket();

        int status = 0;
        if (resp.compare(0, 5, "HTTP/") == 0) {
            size_t sp = resp.find(' ');
            if (sp != std::string::npos) status = std::atoi(resp.c_str() + sp + 1);
        }
        if (status == 200) {
            cam_ota_ok_ = true;
            Serial.printf("[OTA] Camera proxy complete: %u bytes -> %s\n",
                          static_cast<unsigned>(cam_ota_bytes_), cam_ota_target_ip_.c_str());
        } else {
            cam_ota_http_status_ = status > 0 ? status : 502;
            size_t sep = resp.find("\r\n\r\n");
            std::string body = (sep != std::string::npos) ? resp.substr(sep + 4) : "";
            json::Value parsed;
            if (!body.empty() && json::parse(body, parsed) && parsed.isObject()) {
                if (const auto* e = parsed.get("error")) {
                    if (e->isObject()) cam_ota_error_ = e->getString("message", "");
                }
            }
            if (cam_ota_error_.empty()) {
                cam_ota_error_ = status > 0
                                     ? ("ESP32-CAM returned HTTP " + std::to_string(status))
                                     : "No response from ESP32-CAM after upload";
            }
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED && cam_ota_auth_ok_) {
        resetCamOtaSocket();
        cam_ota_error_ = "Upload aborted";
    }
}

void WebServerManager::handleCamOtaDone() {
    ++request_count_;
    if (!cam_ota_auth_ok_) {
        sendOtaError(401, "UNAUTHORIZED", "Missing or invalid dashboard authorization token");
        return;
    }
    if (!cam_ota_ok_) {
        const char* code = cam_ota_http_status_ == 413
                               ? "PAYLOAD_TOO_LARGE"
                               : (cam_ota_http_status_ == 503 ? "CAMERA_UNAVAILABLE" : "OTA_FAILED");
        sendOtaError(cam_ota_http_status_, code,
                     cam_ota_error_.empty() ? "ESP32-CAM OTA update failed" : cam_ota_error_);
        return;
    }
    if (ota_cb_.log_event) {
        ota_cb_.log_event("ota_updated",
                          "ESP32-CAM (" + cam_ota_target_ip_ + ") firmware updated (" +
                              std::to_string(cam_ota_bytes_) + " B)");
    }
    json::Builder jb(256);
    jb.beginObject();
    jb.keyValue("ok", true);
    jb.keyValue("target", "camera");
    jb.keyValue("ip", cam_ota_target_ip_);
    jb.keyValue("bytes", static_cast<uint64_t>(cam_ota_bytes_));
    jb.keyValue("rebooting", true);
    jb.endObject();
    server_.sendHeader("Cache-Control", "no-store");
    server_.send(200, "application/json", jb.str().c_str());
}

void WebServerManager::loop() {
    server_.handleClient();
}

void WebServerManager::handleUploadChunk(uint32_t max_bytes) {
    HTTPUpload& upload = server_.upload();
    if (upload.status == UPLOAD_FILE_START) {
        upload_buf_.clear();
        upload_overflow_ = false;
        upload_max_bytes_ = max_bytes;
        // Reserve once for the declared multipart size so receiving a JPEG does not
        // require a transient old+new buffer allocation during vector growth.
        if (server_.hasHeader("Content-Length")) {
            long declared = server_.header("Content-Length").toInt();
            if (declared > 0) {
                size_t want = static_cast<size_t>(declared);
                if (want > static_cast<size_t>(max_bytes)) want = max_bytes;
                if (want > upload_buf_.capacity()) {
                    upload_buf_.reserve(want);
                }
            }
        }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (!upload_overflow_) {
            if (upload_buf_.size() + upload.currentSize > upload_max_bytes_) {
                upload_buf_.clear();
                upload_overflow_ = true;
            } else {
                upload_buf_.insert(upload_buf_.end(), upload.buf, upload.buf + upload.currentSize);
            }
        }
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        upload_buf_.clear();
        upload_overflow_ = false;
    }
}

HttpRequest WebServerManager::buildHttpRequest(bool include_plain_as_binary) {
    HttpRequest req;
    req.method = methodToString(server_.method());
    req.path = std::string(server_.uri().c_str());

    for (int i = 0; i < server_.args(); ++i) {
        String name = server_.argName(i);
        if (name == "plain") {
            const String& plain = server_.arg(i);
            if (include_plain_as_binary) {
                req.binary_body.assign(
                    reinterpret_cast<const uint8_t*>(plain.c_str()),
                    reinterpret_cast<const uint8_t*>(plain.c_str()) + plain.length());
            } else {
                req.body.assign(plain.c_str(), plain.length());
            }
        } else {
            req.query[std::string(name.c_str())] = std::string(server_.arg(i).c_str());
        }
    }

    for (size_t i = 0; i < sizeof(COLLECTED_HEADERS) / sizeof(COLLECTED_HEADERS[0]); ++i) {
        if (server_.hasHeader(COLLECTED_HEADERS[i])) {
            req.headers[toLowerCopy(COLLECTED_HEADERS[i])] =
                std::string(server_.header(COLLECTED_HEADERS[i]).c_str());
        }
    }
    return req;
}

void WebServerManager::sendHttpResponse(const HttpResponse& resp) {
    server_.sendHeader("Cache-Control", "no-store");
    if (resp.is_binary) {
        server_.setContentLength(resp.binary_body.size());
        server_.send(resp.status, resp.content_type.c_str(), "");
        if (!resp.binary_body.empty()) {
            server_.sendContent(reinterpret_cast<const char*>(resp.binary_body.data()), resp.binary_body.size());
        }
    } else {
        server_.send(resp.status, resp.content_type.c_str(),
                     String(resp.body.c_str(), resp.body.size()));
    }
}

bool WebServerManager::tryServeLittleFsAsset(const std::string& fs_path, const char* content_type, bool gzipped) {
    if (!LittleFS.exists(fs_path.c_str())) return false;
    File f = LittleFS.open(fs_path.c_str(), FILE_READ);
    if (!f || f.isDirectory()) return false;
    size_t sz = f.size();
    if (sz == 0) {
        f.close();
        return false;
    }
    if (gzipped) {
        // Do NOT call streamFile() here: ESP32 WebServer::streamFile() also emits
        // Content-Encoding: gzip for .gz files, causing duplicate headers and
        // ERR_CONTENT_DECODING_FAILED in Chrome.
        server_.sendHeader("Content-Encoding", "gzip");
    }
    server_.sendHeader("Cache-Control", "max-age=3600");
    server_.setContentLength(sz);
    server_.send(200, content_type, "");
    WiFiClient client = server_.client();
    uint8_t buf[1024];
    while (f.available() && client.connected()) {
        size_t n = f.read(buf, sizeof(buf));
        if (n == 0) break;
        client.write(buf, n);
    }
    f.close();
    return true;
}

void WebServerManager::handleStaticOrNotFound() {
    ++request_count_;
    std::string uri(server_.uri().c_str());

    if (uri.rfind("/api/", 0) == 0) {
        bool is_ref_upload = (server_.method() == HTTP_POST &&
                              uri.size() > 10 &&
                              uri.compare(uri.size() - 10, 10, "/reference") == 0);
        HttpRequest req = buildHttpRequest(is_ref_upload);
        sendHttpResponse(router_.handle(req));
        return;
    }

    if (server_.method() == HTTP_GET) {
        if (uri == "/" || uri == "/index.html") {
            if (tryServeLittleFsAsset("/www/index.html.gz", "text/html; charset=utf-8", true)) return;
            if (tryServeLittleFsAsset("/www/index.html", "text/html; charset=utf-8", false)) return;
            server_.send(200, "text/html; charset=utf-8", FALLBACK_HTML);
            return;
        }
        if (uri == "/app.css") {
            if (tryServeLittleFsAsset("/www/app.css.gz", "text/css; charset=utf-8", true)) return;
            if (tryServeLittleFsAsset("/www/app.css", "text/css; charset=utf-8", false)) return;
        }
        if (uri == "/app.js") {
            if (tryServeLittleFsAsset("/www/app.js.gz", "application/javascript; charset=utf-8", true)) return;
            if (tryServeLittleFsAsset("/www/app.js", "application/javascript; charset=utf-8", false)) return;
        }
        // Single-page app fallback routes
        if (uri.find('.') == std::string::npos) {
            if (tryServeLittleFsAsset("/www/index.html.gz", "text/html; charset=utf-8", true)) return;
        }
    }

    server_.send(404, "text/plain", "Not Found");
}

}  // namespace dargy

#endif
