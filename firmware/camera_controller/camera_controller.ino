#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_camera.h>
#include <esp_task_wdt.h>

#include "src/cam_config.h"
#include "src/camera_pins.h"
#if __has_include("src/secrets.h")
#include "src/secrets.h"
#endif

using namespace dargy_cam;

namespace {

Preferences g_prefs;
CamRuntimeConfig g_cfg;
WebServer g_cam_server(80);

struct KnownWifi {
    const char* ssid;
    const char* pass;
    const char* static_ip;
    const char* gateway;
    const char* subnet;
    bool is_hotspot;
};

#ifdef DARGY_KNOWN_WIFIS
constexpr KnownWifi kKnownWifis[] = DARGY_KNOWN_WIFIS;
constexpr size_t kKnownWifiCount = sizeof(kKnownWifis) / sizeof(kKnownWifis[0]);
#else
constexpr KnownWifi kKnownWifis[] = {};
constexpr size_t kKnownWifiCount = 0;
#endif

size_t g_known_wifi_index = 0;

bool useKnownWifis() {
    return kKnownWifiCount > 0 && (g_cfg.wifi_ssid.empty() || g_cfg.wifi_ssid == "Dargy-AP");
}

void currentWifiCredentials(const char*& out_ssid, const char*& out_pass,
                            const char*& out_gateway, const char*& out_subnet,
                            bool& out_is_hotspot) {
    if (useKnownWifis()) {
        size_t idx = g_known_wifi_index % kKnownWifiCount;
        out_ssid = kKnownWifis[idx].ssid;
        out_pass = kKnownWifis[idx].pass;
        out_gateway = kKnownWifis[idx].gateway;
        out_subnet = kKnownWifis[idx].subnet;
        out_is_hotspot = kKnownWifis[idx].is_hotspot;
        return;
    }
    out_ssid = g_cfg.wifi_ssid.c_str();
    out_pass = g_cfg.wifi_pass.c_str();
    out_gateway = g_cfg.gateway.c_str();
    out_subnet = g_cfg.subnet.empty() ? "255.255.255.0" : g_cfg.subnet.c_str();
    out_is_hotspot = (g_cfg.gateway == "172.16.147.1");
}

void advanceKnownWifi() {
    if (useKnownWifis() && kKnownWifiCount > 1) {
        g_known_wifi_index = (g_known_wifi_index + 1) % kKnownWifiCount;
    }
}

bool g_camera_ready = false;
bool g_fast_stream_active = false;
String g_cam_init_error;
String g_last_error;
bool g_registered = false;
uint32_t g_last_mdns_try_ms = 0;
bool g_ota_started = false;
bool g_ota_auth_ok = false;
bool g_ota_header_checked = false;
bool g_ota_update_started = false;
bool g_ota_update_ok = false;
size_t g_ota_bytes_written = 0;
uint8_t* g_ota_psram_buf = nullptr;
constexpr size_t CAM_OTA_PSRAM_CAP = 0x1E0000;  // 1,966,080 B (min_spiffs OTA slot)
String g_ota_error;
bool g_using_static_ip = false;
bool g_static_ip_tried = false;

constexpr const char* OTA_HTML =
    "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Dargy ESP32-CAM OTA</title>"
    "<style>body{font-family:system-ui,sans-serif;background:#0f172a;color:#f8fafc;display:grid;place-items:center;min-height:100vh;margin:0}"
    ".box{background:#1e293b;border:1px solid #475569;border-radius:12px;padding:1.5rem;width:min(420px,92vw);box-sizing:border-box}"
    "h2{margin:0 0 .4rem}"
    "input[type=password],button{width:100%;padding:.65rem;margin-top:.7rem;border-radius:8px;border:1px solid #64748b;box-sizing:border-box;background:#0f172a;color:#f8fafc}"
    "button{background:#38bdf8;color:#041e2e;font-weight:700;border:none;cursor:pointer}button:disabled{opacity:.55;cursor:not-allowed}"
    ".drop{position:relative;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:.25rem;min-height:110px;margin-top:.8rem;padding:1rem;border:1.5px dashed #64748b;border-radius:10px;background:rgba(15,23,42,.55);text-align:center;cursor:pointer;transition:.16s}"
    ".drop:hover,.drop.over{border-color:#38bdf8;background:rgba(56,189,248,.1)}"
    ".drop.ok{border-style:solid;border-color:#22c55e;background:rgba(34,197,94,.08)}"
    ".drop input{position:absolute;inset:0;opacity:0;cursor:pointer;width:100%;height:100%}"
    ".dt{font-size:.9rem;font-weight:600;color:#f8fafc}.ds{font-size:.78rem;color:#94a3b8}"
    ".prog{display:none;height:10px;background:#0f172a;border:1px solid #475569;border-radius:999px;overflow:hidden;margin-top:.85rem}"
    ".bar{height:100%;width:0%;background:linear-gradient(90deg,#0284c7,#38bdf8);transition:width .12s}"
    ".st{margin-top:.6rem;font-size:.82rem;color:#cbd5e1;min-height:1.1em;word-break:break-word}"
    ".st.ok{color:#4ade80}.st.err{color:#f87171}</style></head>"
    "<body><div class='box'><h2>ESP32-CAM Wireless Update</h2>"
    "<p style='font-size:.86rem;color:#cbd5e1;margin:0 0 .4rem'>Upload compiled <code>camera_controller.ino.bin</code> (min_spiffs).</p>"
    "<form id='f' method='POST' action='/update' enctype='multipart/form-data'>"
    "<input type='password' id='tok' name='token' placeholder='Device token (if configured)'>"
    "<label class='drop' id='dz'><input type='file' id='fw' name='firmware' accept='.bin' required>"
    "<span class='dt' id='dt'>Drop .bin file here</span><span class='ds' id='ds'>or click to browse</span></label>"
    "<button id='btn' type='submit'>Upload &amp; Reboot</button>"
    "<div class='prog' id='prog'><div class='bar' id='bar'></div></div>"
    "<div class='st' id='st'></div></form></div>"
    "<script>const dz=document.getElementById('dz'),fw=document.getElementById('fw'),dt=document.getElementById('dt'),ds=document.getElementById('ds'),"
    "f=document.getElementById('f'),btn=document.getElementById('btn'),prog=document.getElementById('prog'),bar=document.getElementById('bar'),st=document.getElementById('st');"
    "const setSt=(t,c)=>{st.textContent=t;st.className='st'+(c?' '+c:'');};"
    "const show=x=>{if(!x)return;dz.classList.add('ok');dt.textContent=x.name;ds.textContent=(x.size/1024).toFixed(1)+' KB ready to upload';setSt('');};"
    "fw.onchange=()=>show(fw.files[0]);"
    "['dragenter','dragover'].forEach(e=>dz.addEventListener(e,ev=>{ev.preventDefault();dz.classList.add('over');}));"
    "['dragleave','drop'].forEach(e=>dz.addEventListener(e,ev=>{ev.preventDefault();dz.classList.remove('over');}));"
    "dz.ondrop=ev=>{const x=ev.dataTransfer.files[0];if(!x)return;if(!x.name.toLowerCase().endsWith('.bin')){ds.textContent='Please drop a .bin file';return;}"
    "const d=new DataTransfer();d.items.add(x);fw.files=d.files;show(x);};"
    "f.onsubmit=ev=>{ev.preventDefault();const x=fw.files[0];if(!x){setSt('Select a .bin file first.','err');return;}"
    "btn.disabled=true;prog.style.display='block';bar.style.width='0%';setSt('Uploading 0%...');"
    "const fd=new FormData(f),xhr=new XMLHttpRequest();xhr.open('POST','/update',true);xhr.timeout=120000;"
    "xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round((e.loaded/e.total)*100);bar.style.width=p+'%';"
    "setSt(p<100?'Uploading '+p+'% ('+(e.loaded/1024).toFixed(0)+'/'+(e.total/1024).toFixed(0)+' KB)...':'Flashing & verifying...');}};"
    "xhr.onload=()=>{btn.disabled=false;if(xhr.status>=200&&xhr.status<300){bar.style.width='100%';setSt('Update successful! ESP32-CAM is rebooting...','ok');}"
    "else{setSt('Failed (HTTP '+xhr.status+'): '+(xhr.responseText||'Check token and .bin file'),'err');}};"
    "xhr.onerror=()=>{btn.disabled=false;setSt('Upload failed: network connection lost.','err');};"
    "xhr.ontimeout=()=>{btn.disabled=false;setSt('Upload failed: request timed out.','err');};"
    "xhr.send(fd);};</script></body></html>";

void clearPendingUpload();

void ensureOtaStarted() {
    if (g_ota_started || WiFi.status() != WL_CONNECTED) return;

    ArduinoOTA.setHostname("dargy-cam");
    if (!g_cfg.device_token.empty()) {
        ArduinoOTA.setPassword(g_cfg.device_token.c_str());
    }
    ArduinoOTA.onStart([]() {
        clearPendingUpload();
        Serial.println("[OTA] Wireless update started");
    });
    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
        esp_task_wdt_reset();
        if (total > 0 && ((progress * 100U) / total) % 25U == 0) {
            Serial.printf("[OTA] %u%%\n", (progress * 100U) / total);
        }
    });
    ArduinoOTA.onEnd([]() {
        Serial.println("\n[OTA] Complete. Rebooting...");
    });
    ArduinoOTA.onError([](ota_error_t error) {
        Serial.printf("[OTA] Error[%u]\n", static_cast<unsigned>(error));
    });
    ArduinoOTA.begin();
    g_ota_started = true;
    Serial.printf("[OTA] Ready at http://%s/update (or Arduino IDE network port 'dargy-cam')\n",
                  WiFi.localIP().toString().c_str());
}

uint32_t g_last_wifi_attempt_ms = 0;
uint32_t g_last_telemetry_ms = 0;
uint32_t g_last_blink_ms = 0;
bool g_led_state = false;

// Bounded single-frame retry buffer (in PSRAM if available)
struct PendingUpload {
    bool active = false;
    uint8_t* buf = nullptr;
    size_t len = 0;
    String request_id;
    String trigger;
    uint8_t retries = 0;
    uint32_t next_retry_ms = 0;
};

PendingUpload g_pending;
String g_serial_line;
uint32_t g_local_req_seq = 1;

framesize_t parseFrameSize(const std::string& fs) {
    if (fs == "QVGA") return FRAMESIZE_QVGA;
    if (fs == "SVGA") return FRAMESIZE_SVGA;
    return FRAMESIZE_VGA;
}

void setStatusLed(bool on) {
    g_led_state = on;
    // Active LOW on AI-Thinker GPIO 33
    digitalWrite(cam_pins::STATUS_LED, on ? LOW : HIGH);
}

void clearPendingUpload() {
    if (g_pending.buf) {
        free(g_pending.buf);
        g_pending.buf = nullptr;
    }
    g_pending.len = 0;
    g_pending.active = false;
    g_pending.retries = 0;
    g_pending.request_id = "";
    g_pending.trigger = "";
}

void loadConfig() {
    g_prefs.begin("sb_cam", false);
    g_cfg.wifi_ssid = g_prefs.getString("ssid", "Dargy-AP").c_str();
    g_cfg.wifi_pass = g_prefs.getString("pass", "").c_str();
    g_cfg.main_host = g_prefs.getString("host", "172.16.147.12").c_str();
    g_cfg.main_port = static_cast<uint16_t>(g_prefs.getUInt("port", 80));
    g_cfg.use_static_ip = g_prefs.getBool("use_static", false);
    g_cfg.static_ip = g_prefs.getString("static_ip", "").c_str();
    g_cfg.gateway = g_prefs.getString("gateway", "172.16.147.1").c_str();
    g_cfg.subnet = g_prefs.getString("subnet", "255.255.255.0").c_str();
    g_cfg.device_id = g_prefs.getString("dev_id", DEFAULT_DEVICE_ID).c_str();
    g_cfg.device_token = g_prefs.getString("token", "").c_str();
    g_cfg.drawer_id = g_prefs.getString("drawer", TARGET_DRAWER_ID).c_str();
    g_cfg.vflip = g_prefs.getBool("vflip", false);
    g_cfg.hmirror = g_prefs.getBool("hmirror", false);
    g_cfg.use_flash_led = g_prefs.getBool("flash", false);
    g_prefs.end();
}

void saveConfig() {
    g_prefs.begin("sb_cam", false);
    g_prefs.putString("ssid", g_cfg.wifi_ssid.c_str());
    g_prefs.putString("pass", g_cfg.wifi_pass.c_str());
    g_prefs.putString("host", g_cfg.main_host.c_str());
    g_prefs.putUInt("port", g_cfg.main_port);
    g_prefs.putBool("use_static", g_cfg.use_static_ip);
    g_prefs.putString("static_ip", g_cfg.static_ip.c_str());
    g_prefs.putString("gateway", g_cfg.gateway.c_str());
    g_prefs.putString("subnet", g_cfg.subnet.c_str());
    g_prefs.putString("dev_id", g_cfg.device_id.c_str());
    g_prefs.putString("token", g_cfg.device_token.c_str());
    g_prefs.putString("drawer", g_cfg.drawer_id.c_str());
    g_prefs.putBool("vflip", g_cfg.vflip);
    g_prefs.putBool("hmirror", g_cfg.hmirror);
    g_prefs.putBool("flash", g_cfg.use_flash_led);
    g_prefs.end();
}

bool initCamera() {
    camera_config_t config;
    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer = LEDC_TIMER_0;
    config.pin_d0 = cam_pins::Y2;
    config.pin_d1 = cam_pins::Y3;
    config.pin_d2 = cam_pins::Y4;
    config.pin_d3 = cam_pins::Y5;
    config.pin_d4 = cam_pins::Y6;
    config.pin_d5 = cam_pins::Y7;
    config.pin_d6 = cam_pins::Y8;
    config.pin_d7 = cam_pins::Y9;
    config.pin_xclk = cam_pins::XCLK;
    config.pin_pclk = cam_pins::PCLK;
    config.pin_vsync = cam_pins::VSYNC;
    config.pin_href = cam_pins::HREF;
    config.pin_sccb_sda = cam_pins::SIOD;
    config.pin_sccb_scl = cam_pins::SIOC;
    config.pin_pwdn = cam_pins::PWDN;
    config.pin_reset = cam_pins::RESET;
    config.xclk_freq_hz = 20000000;
    config.pixel_format = PIXFORMAT_JPEG;
    config.frame_size = parseFrameSize(g_cfg.frame_size);
    config.jpeg_quality = g_cfg.jpeg_quality;
    config.fb_count = psramFound() ? 2 : 1;
    config.grab_mode = psramFound() ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY;

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        g_cam_init_error = String("OV2640 init failed: 0x") + String(err, HEX);
        g_last_error = g_cam_init_error;
        Serial.println("[Cam] " + g_cam_init_error);
        g_camera_ready = false;
        return false;
    }

    sensor_t* s = esp_camera_sensor_get();
    if (s) {
        s->set_vflip(s, g_cfg.vflip ? 1 : 0);
        s->set_hmirror(s, g_cfg.hmirror ? 1 : 0);
        s->set_whitebal(s, 1);
        s->set_awb_gain(s, 1);
        s->set_exposure_ctrl(s, 1);
        s->set_gain_ctrl(s, 1);
    }

    g_camera_ready = true;
    g_cam_init_error = "";
    g_last_error = "";
    Serial.printf("[Cam] OV2640 initialized (%s, PSRAM=%s)\n",
                  g_cfg.frame_size.c_str(), psramFound() ? "yes" : "no");
    return true;
}

void applyCameraParams(uint8_t quality, const std::string& frame_size) {
    if (!g_camera_ready) return;
    sensor_t* s = esp_camera_sensor_get();
    if (!s) return;
    if (quality >= 10 && quality <= 45 && quality != g_cfg.jpeg_quality) {
        g_cfg.jpeg_quality = quality;
        s->set_quality(s, quality);
    }
    if (!frame_size.empty() && frame_size != g_cfg.frame_size) {
        g_cfg.frame_size = frame_size;
        s->set_framesize(s, parseFrameSize(frame_size));
    }
}

bool extractJsonBool(const String& json, const char* key, bool fallback) {
    String pat = String("\"") + key + "\":";
    int idx = json.indexOf(pat);
    if (idx < 0) return fallback;
    String rest = json.substring(idx + pat.length());
    rest.trim();
    if (rest.startsWith("true")) return true;
    if (rest.startsWith("false")) return false;
    return fallback;
}

String extractJsonString(const String& json, const char* key, const String& fallback = "") {
    String pat = String("\"") + key + "\":\"";
    int idx = json.indexOf(pat);
    if (idx < 0) return fallback;
    int start = idx + pat.length();
    int end = json.indexOf('"', start);
    if (end < 0) return fallback;
    return json.substring(start, end);
}

int extractJsonInt(const String& json, const char* key, int fallback) {
    String pat = String("\"") + key + "\":";
    int idx = json.indexOf(pat);
    if (idx < 0) return fallback;
    String rest = json.substring(idx + pat.length());
    rest.trim();
    return rest.toInt();
}

String mainUrl(const char* path) {
    return String("http://") + g_cfg.main_host.c_str() + ":" + String(g_cfg.main_port) + path;
}

bool tryDiscoverMainHost() {
    if (WiFi.status() != WL_CONNECTED) return false;
    uint32_t now = millis();
    if (g_last_mdns_try_ms != 0 && (now - g_last_mdns_try_ms) < 8000) return false;
    g_last_mdns_try_ms = now;

    IPAddress resolved = MDNS.queryHost("dargy", 1500);
    if (resolved && resolved != IPAddress(0, 0, 0, 0)) {
        std::string ip_str = resolved.toString().c_str();
        if (ip_str != g_cfg.main_host) {
            Serial.printf("[Cam] mDNS discovered Main ESP32 at %s (was %s)\n",
                          ip_str.c_str(), g_cfg.main_host.c_str());
            g_cfg.main_host = ip_str;
            saveConfig();
            return true;
        }
    }
    return false;
}

bool registerWithMain() {
    if (WiFi.status() != WL_CONNECTED || g_cfg.device_token.empty()) return false;

    HTTPClient http;
    http.setTimeout(3500);
    http.begin(mainUrl("/api/devices/register"));
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-ID", g_cfg.device_id.c_str());
    http.addHeader("X-Device-Token", g_cfg.device_token.c_str());

    String payload = String("{\"firmware_version\":\"") + CAM_FIRMWARE_VERSION +
                     "\",\"ip\":\"" + WiFi.localIP().toString() +
                     "\",\"camera_model\":\"OV2640-160\"}";
    int code = http.POST(payload);
    String body = (code > 0) ? http.getString() : "";
    http.end();

    if (code == 200) {
        g_registered = true;
        int q = extractJsonInt(body, "jpeg_quality", g_cfg.jpeg_quality);
        String fs = extractJsonString(body, "frame_size", g_cfg.frame_size.c_str());
        applyCameraParams(static_cast<uint8_t>(q), fs.c_str());
        Serial.printf("[Cam] Registered with Main ESP32 at %s\n", g_cfg.main_host.c_str());
        return true;
    }
    g_last_error = String("Register HTTP ") + String(code);
    if (code < 0) {
        tryDiscoverMainHost();
    }
    return false;
}

camera_fb_t* captureHighResFrame() {
    if (!g_camera_ready) return nullptr;
    sensor_t* s = esp_camera_sensor_get();
    framesize_t prev_fs = parseFrameSize(g_cfg.frame_size);
    uint8_t prev_q = g_cfg.jpeg_quality;

    if (s && psramFound()) {
        // High-res capture (XGA 1024x768, quality 10) for accurate AI/CV detection
        s->set_framesize(s, FRAMESIZE_XGA);
        s->set_quality(s, 10);
        esp_task_wdt_reset();
    }

    // Flush 2 old buffered frames so exposure & contents match current state
    for (int i = 0; i < 2; ++i) {
        camera_fb_t* stale = esp_camera_fb_get();
        if (stale) esp_camera_fb_return(stale);
    }

    camera_fb_t* fb = esp_camera_fb_get();

    if (s && psramFound()) {
        // Restore live stream resolution/quality immediately
        s->set_framesize(s, g_fast_stream_active ? FRAMESIZE_QVGA : prev_fs);
        s->set_quality(s, g_fast_stream_active ? 28 : prev_q);
    }
    return fb;
}

bool captureToPending(const String& req_id, const String& trigger) {
    if (!g_camera_ready) {
        g_last_error = "Camera hardware not ready";
        return false;
    }
    if (g_pending.active) {
        // Avoid queuing unbounded frames; replace stale pending frame only if newer trigger arrives
        clearPendingUpload();
    }

    if (g_cfg.use_flash_led) {
        digitalWrite(cam_pins::FLASH_LED, HIGH);
    }

    // Settle delay prevents motion blur right after drawer movement
    delay(g_cfg.settle_delay_ms);
    esp_task_wdt_reset();

    camera_fb_t* fb = captureHighResFrame();
    if (g_cfg.use_flash_led) {
        digitalWrite(cam_pins::FLASH_LED, LOW);
    }
    if (!fb) {
        g_last_error = "esp_camera_fb_get returned null";
        return false;
    }

    bool valid_jpeg = (fb->len >= 4 && fb->len <= 122880 &&
                       fb->buf[0] == 0xFF && fb->buf[1] == 0xD8 &&
                       fb->buf[fb->len - 2] == 0xFF && fb->buf[fb->len - 1] == 0xD9);
    if (!valid_jpeg) {
        g_last_error = "Invalid/oversized JPEG frame";
        esp_camera_fb_return(fb);
        return false;
    }

    uint8_t* copy = psramFound()
                        ? static_cast<uint8_t*>(ps_malloc(fb->len))
                        : static_cast<uint8_t*>(malloc(fb->len));
    if (!copy) {
        g_last_error = "Out of memory allocating JPEG copy";
        esp_camera_fb_return(fb);
        return false;
    }
    memcpy(copy, fb->buf, fb->len);
    size_t len = fb->len;
    esp_camera_fb_return(fb);

    g_pending.buf = copy;
    g_pending.len = len;
    g_pending.active = true;
    g_pending.request_id = req_id;
    g_pending.trigger = trigger;
    g_pending.retries = 0;
    g_pending.next_retry_ms = millis();
    g_last_error = "";
    Serial.printf("[Cam] Captured %u bytes (req=%s)\n", static_cast<unsigned>(len), req_id.c_str());
    return true;
}

constexpr const char* UPLOAD_BOUNDARY = "----DargyCamFrame7d91c3a1";

// Streams a single multipart/form-data JPEG part without duplicating the frame in RAM.
class MultipartJpegStream : public Stream {
public:
    MultipartJpegStream(const String& head, const uint8_t* jpeg, size_t jpeg_len, const String& tail)
        : head_(head),
          jpeg_(jpeg),
          jpeg_len_(jpeg_len),
          tail_(tail),
          head_len_(head.length()),
          tail_len_(tail.length()),
          pos_(0),
          total_(head_len_ + jpeg_len_ + tail_len_) {}

    size_t totalSize() const { return total_; }

    int available() override {
        return pos_ < total_ ? static_cast<int>(total_ - pos_) : 0;
    }

    int read() override {
        if (pos_ >= total_) return -1;
        uint8_t b = 0;
        if (pos_ < head_len_) {
            b = static_cast<uint8_t>(head_[pos_]);
        } else if (pos_ < head_len_ + jpeg_len_) {
            b = jpeg_[pos_ - head_len_];
        } else {
            b = static_cast<uint8_t>(tail_[pos_ - head_len_ - jpeg_len_]);
        }
        ++pos_;
        return b;
    }

    int peek() override {
        if (pos_ >= total_) return -1;
        if (pos_ < head_len_) return static_cast<uint8_t>(head_[pos_]);
        if (pos_ < head_len_ + jpeg_len_) return jpeg_[pos_ - head_len_];
        return static_cast<uint8_t>(tail_[pos_ - head_len_ - jpeg_len_]);
    }

    size_t readBytes(char* buffer, size_t length) override {
        if (!buffer || length == 0 || pos_ >= total_) return 0;
        size_t want = total_ - pos_;
        if (want > length) want = length;
        size_t copied = 0;
        while (copied < want) {
            size_t n = 0;
            const char* src = nullptr;
            if (pos_ < head_len_) {
                n = head_len_ - pos_;
                src = head_.c_str() + pos_;
            } else if (pos_ < head_len_ + jpeg_len_) {
                size_t off = pos_ - head_len_;
                n = jpeg_len_ - off;
                src = reinterpret_cast<const char*>(jpeg_ + off);
            } else {
                size_t off = pos_ - head_len_ - jpeg_len_;
                n = tail_len_ - off;
                src = tail_.c_str() + off;
            }
            if (n > want - copied) n = want - copied;
            memcpy(buffer + copied, src, n);
            pos_ += n;
            copied += n;
        }
        return copied;
    }

    size_t write(uint8_t) override { return 0; }

private:
    String head_;
    const uint8_t* jpeg_;
    size_t jpeg_len_;
    String tail_;
    size_t head_len_;
    size_t tail_len_;
    size_t pos_;
    size_t total_;
};

bool uploadPending() {
    if (!g_pending.active || !g_pending.buf || g_pending.len == 0) return false;
    if (WiFi.status() != WL_CONNECTED || g_cfg.device_token.empty()) return false;

    // Main's ESP32 WebServer only preserves binary POST bodies via multipart file parts;
    // non-form bodies are read into an Arduino String and truncated at the first NUL byte.
    String head = String("--") + UPLOAD_BOUNDARY + "\r\n" +
                  "Content-Disposition: form-data; name=\"image\"; filename=\"capture.jpg\"\r\n" +
                  "Content-Type: image/jpeg\r\n\r\n";
    String tail = String("\r\n--") + UPLOAD_BOUNDARY + "--\r\n";
    MultipartJpegStream body(head, g_pending.buf, g_pending.len, tail);

    HTTPClient http;
    http.setTimeout(5000);
    http.begin(mainUrl("/api/camera/upload"));
    http.addHeader("Content-Type", String("multipart/form-data; boundary=") + UPLOAD_BOUNDARY);
    http.addHeader("X-Device-ID", g_cfg.device_id.c_str());
    http.addHeader("X-Device-Token", g_cfg.device_token.c_str());
    http.addHeader("X-Request-ID", g_pending.request_id);
    http.addHeader("X-Drawer-ID", g_cfg.drawer_id.c_str());
    http.addHeader("X-Trigger", g_pending.trigger);

    int code = http.sendRequest("POST", &body, body.totalSize());
    http.end();

    if (code == 200 || code == 201) {
        Serial.printf("[Cam] Uploaded JPEG (%u B, HTTP %d)\n",
                      static_cast<unsigned>(g_pending.len), code);
        clearPendingUpload();
        g_last_error = "";
        return true;
    }

    ++g_pending.retries;
    g_last_error = String("Upload failed HTTP ") + String(code);
    Serial.printf("[Cam] %s (retry %u/3)\n", g_last_error.c_str(), g_pending.retries);
    if (g_pending.retries >= 3) {
        clearPendingUpload();
    } else {
        uint32_t backoff = 1000UL << (g_pending.retries - 1);
        g_pending.next_retry_ms = millis() + backoff;
    }
    return false;
}

void sendTelemetryHeartbeat() {
    if (WiFi.status() != WL_CONNECTED || g_cfg.device_token.empty()) return;
    if (!g_registered) {
        registerWithMain();
    }

    HTTPClient http;
    http.setTimeout(5000);
    http.begin(mainUrl("/api/devices/telemetry"));
    http.addHeader("Content-Type", "application/json");
    http.addHeader("X-Device-ID", g_cfg.device_id.c_str());
    http.addHeader("X-Device-Token", g_cfg.device_token.c_str());

    String payload = String("{\"ip\":\"") + WiFi.localIP().toString() +
                     "\",\"rssi\":" + String(WiFi.RSSI()) +
                     ",\"free_heap\":" + String(ESP.getFreeHeap()) +
                     ",\"free_psram\":" + String(ESP.getFreePsram()) +
                     ",\"last_error\":\"" + g_last_error + "\"}";

    int code = http.POST(payload);
    String body = (code > 0) ? http.getString() : "";
    http.end();

    if (code == 200) {
        if (g_last_error.startsWith("Telemetry HTTP") ||
            g_last_error.startsWith("Register HTTP") ||
            g_last_error == "Invalid device token") {
            g_last_error = g_cam_init_error;
        }
        int q = extractJsonInt(body, "jpeg_quality", g_cfg.jpeg_quality);
        String fs = extractJsonString(body, "frame_size", g_cfg.frame_size.c_str());
        applyCameraParams(static_cast<uint8_t>(q), fs.c_str());

        if (extractJsonBool(body, "capture_requested", false) && !g_pending.active) {
            String req_id = extractJsonString(body, "request_id", String("cam-") + String(g_local_req_seq++));
            String trig = extractJsonString(body, "trigger", "telemetry_poll");
            if (captureToPending(req_id, trig)) {
                uploadPending();
            }
        }
    } else if (code == 401) {
        g_last_error = "Invalid device token";
    } else if (code < 0) {
        g_registered = false;
        g_last_error = String("Telemetry HTTP ") + String(code);
    }
}

void processSerialLine(const String& line) {
    String cmd = line;
    cmd.trim();
    if (cmd.isEmpty()) return;

    if (cmd.equalsIgnoreCase("STATUS")) {
        Serial.printf("[Cam] FW=%s WiFi=%d IP=%s Main=%s:%u CamReady=%d Reg=%d Err=%s\n",
                      CAM_FIRMWARE_VERSION,
                      WiFi.status() == WL_CONNECTED ? 1 : 0,
                      WiFi.localIP().toString().c_str(),
                      g_cfg.main_host.c_str(),
                      g_cfg.main_port,
                      g_camera_ready ? 1 : 0,
                      g_registered ? 1 : 0,
                      g_last_error.c_str());
        return;
    }
    if (cmd.startsWith("SET_CAM ")) {
        // Format: SET_CAM <ssid> <pass_or_NONE> <main_host> <device_id> <device_token>
        int p1 = cmd.indexOf(' ', 8);
        int p2 = p1 > 0 ? cmd.indexOf(' ', p1 + 1) : -1;
        int p3 = p2 > 0 ? cmd.indexOf(' ', p2 + 1) : -1;
        int p4 = p3 > 0 ? cmd.indexOf(' ', p3 + 1) : -1;
        if (p1 < 0 || p2 < 0 || p3 < 0 || p4 < 0) {
            Serial.println("[Cam] Usage: SET_CAM <ssid> <pass_or_NONE> <main_host> <device_id> <device_token>");
            return;
        }
        String ssid = cmd.substring(8, p1);
        String pass = cmd.substring(p1 + 1, p2);
        String host = cmd.substring(p2 + 1, p3);
        String dev_id = cmd.substring(p3 + 1, p4);
        String tok = cmd.substring(p4 + 1);

        g_cfg.wifi_ssid = ssid.c_str();
        g_cfg.wifi_pass = (pass == "NONE") ? "" : pass.c_str();
        g_cfg.main_host = host.c_str();
        g_cfg.device_id = dev_id.c_str();
        g_cfg.device_token = tok.c_str();
        saveConfig();
        g_registered = false;
        WiFi.disconnect(true);
        g_static_ip_tried = false;
        g_using_static_ip = false;
        if (g_cfg.use_static_ip && !g_cfg.static_ip.empty() && !g_cfg.gateway.empty()) {
            IPAddress lip, gw, sn;
            if (lip.fromString(g_cfg.static_ip.c_str()) && gw.fromString(g_cfg.gateway.c_str()) &&
                sn.fromString(g_cfg.subnet.empty() ? "255.255.255.0" : g_cfg.subnet.c_str())) {
                if (WiFi.config(lip, gw, sn, gw)) {
                    g_using_static_ip = true;
                    g_static_ip_tried = true;
                }
            }
        } else {
            WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
        }
        WiFi.begin(g_cfg.wifi_ssid.c_str(), g_cfg.wifi_pass.c_str());
        Serial.println("[Cam] Saved camera provisioning and reconnecting Wi-Fi");
        return;
    }
    if (cmd.startsWith("SET_CAM_IP ")) {
        int p1 = cmd.indexOf(' ', 11);
        int p2 = p1 > 0 ? cmd.indexOf(' ', p1 + 1) : -1;
        if (p1 < 0) {
            Serial.println("[Cam] Usage: SET_CAM_IP <static_ip> <gateway> [subnet]");
            return;
        }
        String ip = cmd.substring(11, p1);
        String gw = p2 > 0 ? cmd.substring(p1 + 1, p2) : cmd.substring(p1 + 1);
        String sn = p2 > 0 ? cmd.substring(p2 + 1) : "255.255.255.0";
        g_cfg.use_static_ip = true;
        g_cfg.static_ip = ip.c_str();
        g_cfg.gateway = gw.c_str();
        g_cfg.subnet = sn.c_str();
        saveConfig();
        IPAddress lip, gwa, sna;
        if (lip.fromString(ip.c_str()) && gwa.fromString(gw.c_str()) && sna.fromString(sn.c_str())) {
            WiFi.disconnect(true);
            WiFi.config(lip, gwa, sna, gwa);
            g_using_static_ip = true;
            g_static_ip_tried = true;
            WiFi.begin(g_cfg.wifi_ssid.c_str(), g_cfg.wifi_pass.c_str());
        }
        Serial.printf("[Cam] Saved static IP %s (gw %s, sn %s)\n", ip.c_str(), gw.c_str(), sn.c_str());
        return;
    }
    if (cmd.equalsIgnoreCase("SET_CAM_DHCP")) {
        g_cfg.use_static_ip = false;
        g_cfg.static_ip = "";
        saveConfig();
        g_using_static_ip = false;
        WiFi.disconnect(true);
        WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
        WiFi.begin(g_cfg.wifi_ssid.c_str(), g_cfg.wifi_pass.c_str());
        Serial.println("[Cam] Switched camera Wi-Fi to DHCP");
        return;
    }
    if (cmd.equalsIgnoreCase("CAPTURE")) {
        String req = String("cli-") + String(g_local_req_seq++);
        if (captureToPending(req, "serial")) {
            uploadPending();
        }
        return;
    }
    Serial.println("[Cam] Commands: STATUS | CAPTURE | SET_CAM <ssid> <pass_or_NONE> <main_host> <device_id> <device_token> | SET_CAM_IP <ip> <gw> [sn] | SET_CAM_DHCP");
}

}  // namespace

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.println("\n[Cam] Booting Dargy ESP32-CAM v" + String(CAM_FIRMWARE_VERSION));

    pinMode(cam_pins::STATUS_LED, OUTPUT);
    setStatusLed(false);
    pinMode(cam_pins::FLASH_LED, OUTPUT);
    digitalWrite(cam_pins::FLASH_LED, LOW);

    esp_task_wdt_init(20, true);
    esp_task_wdt_add(nullptr);

    loadConfig();
    initCamera();

    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);
    const char* init_ssid = "";
    const char* init_pass = "";
    const char* init_gw = "";
    const char* init_sn = "";
    bool init_is_hotspot = false;
    currentWifiCredentials(init_ssid, init_pass, init_gw, init_sn, init_is_hotspot);
    if (init_ssid && init_ssid[0] != '\0') {
        if (g_cfg.use_static_ip && !g_cfg.static_ip.empty() && init_gw && init_gw[0] != '\0') {
            IPAddress lip, gw, sn;
            if (lip.fromString(g_cfg.static_ip.c_str()) && gw.fromString(init_gw) &&
                sn.fromString((init_sn && init_sn[0] != '\0') ? init_sn : "255.255.255.0")) {
                if (WiFi.config(lip, gw, sn, gw)) {
                    g_using_static_ip = true;
                    g_static_ip_tried = true;
                    Serial.printf("[Cam] Applying static IP %s (gw %s)\n",
                                  lip.toString().c_str(), gw.toString().c_str());
                }
            }
        } else {
            WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
        }
        Serial.printf("[Cam] Connecting Wi-Fi to '%s' (%s, gw=%s)...\n",
                      init_ssid, init_is_hotspot ? "hotspot" : "router", init_gw);
        WiFi.begin(init_ssid, init_pass);
        g_last_wifi_attempt_ms = millis();
    }

    // Local HTTP endpoint so Main ESP32 or Laptop Hub can trigger capture or preview frames
    g_cam_server.on("/health", HTTP_GET, []() {
        String json = String("{\"ok\":true,\"firmware_version\":\"") + CAM_FIRMWARE_VERSION +
                      "\",\"camera_ready\":" + (g_camera_ready ? "true" : "false") +
                      ",\"camera_error\":\"" + g_cam_init_error +
                      "\",\"main_host\":\"" + g_cfg.main_host.c_str() +
                      "\",\"registered\":" + (g_registered ? "true" : "false") +
                      ",\"free_heap\":" + String(ESP.getFreeHeap()) +
                      ",\"free_psram\":" + String(ESP.getFreePsram()) +
                      ",\"last_error\":\"" + g_last_error + "\"}";
        g_cam_server.send(200, "application/json", json);
    });
    // Single live JPEG frame for Laptop Hub preview / polling:
    //   ?hd=1   -> high-res XGA (1024x768, q=10) for accurate AI/CV detection
    //   ?fast=1 -> low-latency QVGA (320x240, q=28) for maximum refresh rate
    g_cam_server.on("/jpg", HTTP_GET, []() {
        if (!g_camera_ready) {
            g_cam_server.send(503, "text/plain", "Camera not ready");
            return;
        }
        bool want_hd = g_cam_server.hasArg("hd") && g_cam_server.arg("hd") == "1";
        bool want_fast = !want_hd && g_cam_server.hasArg("fast") && g_cam_server.arg("fast") == "1";
        if (!want_hd && want_fast != g_fast_stream_active) {
            sensor_t* s = esp_camera_sensor_get();
            if (s) {
                g_fast_stream_active = want_fast;
                s->set_framesize(s, want_fast ? FRAMESIZE_QVGA : parseFrameSize(g_cfg.frame_size));
                s->set_quality(s, want_fast ? 28 : g_cfg.jpeg_quality);
            }
        }
        camera_fb_t* fb = want_hd ? captureHighResFrame() : esp_camera_fb_get();
        if (!fb) {
            g_cam_server.send(500, "text/plain", "Capture failed");
            return;
        }
        WiFiClient client = g_cam_server.client();
        client.print("HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: ");
        client.print(fb->len);
        client.print("\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
        client.write(fb->buf, fb->len);
        esp_camera_fb_return(fb);
    });
    // Live MJPEG stream for Laptop Hub direct video preview (browser/hub-only; closes cleanly on disconnect)
    g_cam_server.on("/stream", HTTP_GET, []() {
        if (!g_camera_ready) {
            g_cam_server.send(503, "text/plain", "Camera not ready");
            return;
        }
        WiFiClient client = g_cam_server.client();
        client.print(
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: multipart/x-mixed-replace; boundary=dargyframe\r\n"
            "Cache-Control: no-store\r\nConnection: close\r\n\r\n");
        uint32_t last_frame_ms = 0;
        while (client.connected()) {
            esp_task_wdt_reset();
            uint32_t now = millis();
            if (now - last_frame_ms < 100) {  // ~10 FPS ceiling keeps Wi-Fi & heat stable
                delay(5);
                continue;
            }
            last_frame_ms = now;
            camera_fb_t* fb = esp_camera_fb_get();
            if (!fb) break;
            client.print("--dargyframe\r\nContent-Type: image/jpeg\r\nContent-Length: ");
            client.print(fb->len);
            client.print("\r\n\r\n");
            size_t sent = client.write(fb->buf, fb->len);
            client.print("\r\n");
            esp_camera_fb_return(fb);
            if (sent == 0) break;
        }
    });
    g_cam_server.on("/capture", HTTP_POST, []() {
        String req = g_cam_server.hasArg("request_id")
                         ? g_cam_server.arg("request_id")
                         : (String("push-") + String(g_local_req_seq++));
        String trig = g_cam_server.hasArg("trigger") ? g_cam_server.arg("trigger") : "direct_trigger";
        if (!captureToPending(req, trig)) {
            g_cam_server.send(500, "application/json",
                              String("{\"ok\":false,\"error\":\"") + g_last_error + "\"}");
            return;
        }
        // Queue the frame and answer immediately: uploadPending() runs from loop() after
        // this response, so Main is free to accept the upload instead of blocking on us.
        g_cam_server.send(202, "application/json",
                          String("{\"ok\":true,\"request_id\":\"") + req + "\",\"uploaded\":false,\"queued\":true}");
    });
    g_cam_server.on("/update", HTTP_GET, []() {
        g_cam_server.send(200, "text/html; charset=utf-8", OTA_HTML);
    });
    g_cam_server.on(
        "/update", HTTP_POST,
        []() {
            g_cam_server.sendHeader("Connection", "close");
            if (!g_ota_auth_ok) {
                g_cam_server.send(401, "application/json",
                                  "{\"ok\":false,\"error\":{\"code\":\"UNAUTHORIZED\",\"message\":\"Unauthorized: invalid device token\"}}");
                return;
            }
            if (!g_ota_update_ok) {
                String msg = g_ota_error.length() ? g_ota_error : String("OTA update failed");
                msg.replace("\"", "'");
                msg.replace("\n", " ");
                msg.replace("\r", " ");
                g_cam_server.send(400, "application/json",
                                  String("{\"ok\":false,\"error\":{\"code\":\"OTA_FAILED\",\"message\":\"") + msg + "\"}}");
                return;
            }
            g_cam_server.send(200, "application/json",
                              String("{\"ok\":true,\"target\":\"camera\",\"bytes\":") +
                                  String(static_cast<unsigned>(g_ota_bytes_written)) +
                                  ",\"rebooting\":true,\"message\":\"OTA update successful. Rebooting...\"}");
            delay(400);
            ESP.restart();
        },
        []() {
            HTTPUpload& upload = g_cam_server.upload();
            if (upload.status == UPLOAD_FILE_START) {
                if (g_ota_psram_buf) {
                    free(g_ota_psram_buf);
                    g_ota_psram_buf = nullptr;
                }
                g_ota_header_checked = false;
                g_ota_update_started = false;
                g_ota_update_ok = false;
                g_ota_bytes_written = 0;
                g_ota_error = "";
                String provided = g_cam_server.hasArg("token")
                                      ? g_cam_server.arg("token")
                                      : g_cam_server.header("X-Device-Token");
                g_ota_auth_ok = g_cfg.device_token.empty() ||
                                (provided == g_cfg.device_token.c_str());
                if (!g_ota_auth_ok) {
                    Serial.println("[OTA] Rejected HTTP update: invalid token");
                    return;
                }
                clearPendingUpload();
                // Buffer the upload in PSRAM so SPI flash erases don't stall TCP RX mid-upload.
                if (psramFound() && ESP.getFreePsram() > (CAM_OTA_PSRAM_CAP + 65536)) {
                    g_ota_psram_buf = static_cast<uint8_t*>(ps_malloc(CAM_OTA_PSRAM_CAP));
                }
                Serial.printf("[OTA] HTTP update start: %s (mode=%s)\n",
                              upload.filename.c_str(), g_ota_psram_buf ? "PSRAM-buffered" : "direct-flash");
            } else if (upload.status == UPLOAD_FILE_WRITE && g_ota_auth_ok && g_ota_error.isEmpty()) {
                if (upload.currentSize == 0) return;
                esp_task_wdt_reset();
                if (!g_ota_header_checked) {
                    g_ota_header_checked = true;
                    if (upload.buf[0] != 0xE9) {
                        g_ota_error = "Invalid ESP32-CAM firmware binary (missing 0xE9 header)";
                        Serial.println("[OTA] " + g_ota_error);
                        return;
                    }
                    if (!g_ota_psram_buf) {
                        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
                            g_ota_error = Update.errorString();
                            Update.printError(Serial);
                            return;
                        }
                        g_ota_update_started = true;
                    }
                }
                if (g_ota_psram_buf) {
                    if (g_ota_bytes_written + upload.currentSize > CAM_OTA_PSRAM_CAP) {
                        g_ota_error = "Firmware exceeds min_spiffs OTA partition (1.87 MB)";
                        free(g_ota_psram_buf);
                        g_ota_psram_buf = nullptr;
                        return;
                    }
                    memcpy(g_ota_psram_buf + g_ota_bytes_written, upload.buf, upload.currentSize);
                    g_ota_bytes_written += upload.currentSize;
                } else {
                    if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
                        g_ota_error = Update.errorString();
                        Update.printError(Serial);
                        Update.abort();
                        g_ota_update_started = false;
                        return;
                    }
                    g_ota_bytes_written += upload.currentSize;
                }
            } else if (upload.status == UPLOAD_FILE_END && g_ota_auth_ok) {
                if (g_ota_psram_buf) {
                    if (g_ota_error.isEmpty() && g_ota_bytes_written > 0) {
                        Serial.printf("[OTA] Received %u B into PSRAM; flashing...\n",
                                      static_cast<unsigned>(g_ota_bytes_written));
                        esp_task_wdt_reset();
                        if (!Update.begin(g_ota_bytes_written, U_FLASH)) {
                            g_ota_error = Update.errorString();
                            Update.printError(Serial);
                        } else {
                            size_t offset = 0;
                            bool write_ok = true;
                            while (offset < g_ota_bytes_written) {
                                esp_task_wdt_reset();
                                size_t chunk = g_ota_bytes_written - offset;
                                if (chunk > 16384) chunk = 16384;
                                if (Update.write(g_ota_psram_buf + offset, chunk) != chunk) {
                                    g_ota_error = Update.errorString();
                                    Update.printError(Serial);
                                    Update.abort();
                                    write_ok = false;
                                    break;
                                }
                                offset += chunk;
                            }
                            if (write_ok) {
                                esp_task_wdt_reset();
                                if (Update.end(true)) {
                                    g_ota_update_ok = true;
                                    Serial.printf("[OTA] HTTP update complete: %u bytes\n",
                                                  static_cast<unsigned>(g_ota_bytes_written));
                                } else {
                                    g_ota_error = Update.errorString();
                                    Update.printError(Serial);
                                }
                            }
                        }
                    } else if (g_ota_error.isEmpty()) {
                        g_ota_error = "Empty firmware upload";
                    }
                    free(g_ota_psram_buf);
                    g_ota_psram_buf = nullptr;
                } else if (g_ota_error.isEmpty() && g_ota_update_started && g_ota_bytes_written > 0) {
                    esp_task_wdt_reset();
                    if (Update.end(true)) {
                        g_ota_update_ok = true;
                        Serial.printf("[OTA] HTTP update complete: %u bytes\n", static_cast<unsigned>(g_ota_bytes_written));
                    } else {
                        g_ota_error = Update.errorString();
                        Update.printError(Serial);
                    }
                } else {
                    if (g_ota_update_started) Update.abort();
                    if (g_ota_error.isEmpty()) g_ota_error = "Empty firmware upload";
                }
                g_ota_update_started = false;
            } else if (upload.status == UPLOAD_FILE_ABORTED && g_ota_auth_ok) {
                if (g_ota_psram_buf) {
                    free(g_ota_psram_buf);
                    g_ota_psram_buf = nullptr;
                }
                if (g_ota_update_started) {
                    Update.abort();
                    g_ota_update_started = false;
                }
                g_ota_error = "Upload aborted";
            }
        });
    static const char* ota_headers[] = {"X-Device-Token"};
    g_cam_server.collectHeaders(ota_headers, 1);
    g_cam_server.begin();
}

void loop() {
    esp_task_wdt_reset();
    uint32_t now = millis();

    while (Serial.available()) {
        char c = static_cast<char>(Serial.read());
        if (c == '\n' || c == '\r') {
            processSerialLine(g_serial_line);
            g_serial_line = "";
        } else if (g_serial_line.length() < 220) {
            g_serial_line += c;
        }
    }

    if (WiFi.status() != WL_CONNECTED) {
        g_registered = false;
        if ((!g_cfg.wifi_ssid.empty() || kKnownWifiCount > 0) && (now - g_last_wifi_attempt_ms) >= 10000) {
            g_last_wifi_attempt_ms = now;
            WiFi.disconnect();
            if (g_using_static_ip) {
                Serial.println("[Cam] Static IP did not connect -> falling back to DHCP");
                g_using_static_ip = false;
                WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
            }
            advanceKnownWifi();
            const char* retry_ssid = "";
            const char* retry_pass = "";
            const char* retry_gw = "";
            const char* retry_sn = "";
            bool retry_is_hotspot = false;
            currentWifiCredentials(retry_ssid, retry_pass, retry_gw, retry_sn, retry_is_hotspot);
            if (retry_ssid && retry_ssid[0] != '\0') {
                Serial.printf("[Cam] Retrying Wi-Fi '%s' (%s, gw=%s)...\n",
                              retry_ssid, retry_is_hotspot ? "hotspot" : "router", retry_gw);
                WiFi.begin(retry_ssid, retry_pass);
            }
        }
    } else {
        ensureOtaStarted();
        ArduinoOTA.handle();
        g_cam_server.handleClient();

        if (g_pending.active && now >= g_pending.next_retry_ms) {
            uploadPending();
        }
        if (now - g_last_telemetry_ms >= 4000) {
            g_last_telemetry_ms = now;
            sendTelemetryHeartbeat();
        }
    }

    // Status LED pattern: fast blink = disconnected, heartbeat blink = connected
    uint32_t interval = (WiFi.status() == WL_CONNECTED && g_camera_ready) ? 1500 : 250;
    if (now - g_last_blink_ms >= interval) {
        g_last_blink_ms = now;
        setStatusLed(!g_led_state);
    }

    delay(10);
}
