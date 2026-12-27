#include "web_server_manager.h"

#ifdef ARDUINO

#include <LittleFS.h>
#include <cctype>

namespace dargy {

namespace {

const char* COLLECTED_HEADERS[] = {
    "Authorization",
    "X-Dargy-Token",
    "X-Device-ID",
    "X-Device-Token",
    "X-Request-ID",
    "X-Drawer-ID",
    "X-Trigger",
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

    server_.onNotFound([this]() { handleStaticOrNotFound(); });
    server_.begin();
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
