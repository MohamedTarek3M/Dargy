# Networking & Wi-Fi Setup Guide

Dargy operates completely on local networks with zero internet or cloud dependency.

---

## 1. Supported Wi-Fi Modes

1. **Station Mode (`STA`)**:
   - Main ESP32 connects to your local Wi-Fi router (2.4 GHz 802.11 b/g/n — ESP32 does not support 5 GHz Wi-Fi).
   - ESP32-CAM connects to the same router SSID and communicates with the Main ESP32 via `http://dargy.local` or its DHCP/static LAN IP.
   - Browsers on phones, tablets, or laptops on the same LAN access `http://dargy.local` (mDNS) or the IP address printed on the ST7789 TFT display and serial monitor.

2. **Access Point Mode (`AP` — Direct Offline Mode)**:
   - Main ESP32 hosts its own Wi-Fi network (default SSID: `Dargy-AP`, IP: `192.168.4.1`).
   - Both client browsers and the ESP32-CAM connect directly to `Dargy-AP` — zero router required.

3. **Auto-Fallback (`AP_STA`)**:
   - On boot, if STA credentials are configured, the Main ESP32 attempts STA connection for a bounded timeout (e.g. 15 seconds).
   - If STA fails (wrong password or router offline), the Main ESP32 brings up its fallback SoftAP (`192.168.4.1`) while periodically retrying STA in the background so users never get locked out of the dashboard.

---

## 2. Credential Provisioning (No Hardcoded Secrets)

- Production firmware ships with **no hardcoded personal Wi-Fi passwords**.
- Initial setup can be performed via:
  1. Connecting to the fallback AP (`Dargy-AP` -> `http://192.168.4.1` -> Settings -> Wi-Fi), OR
  2. Sending a serial provisioning command over USB (`SET_WIFI <ssid> <password>`) during initial bench setup, OR
  3. Creating a local git-ignored `secrets.h` override during bench testing (never committed).
- All credentials are stored in ESP32 NVS (`Preferences`) and masked in every API response.

---

## 3. Reconnection & Resilience

- **Main ESP32**: Non-blocking reconnection check every 10 seconds with exponential backoff; never pauses HX711 reading or reed-switch monitoring during Wi-Fi loss.
- **ESP32-CAM**: Retries Wi-Fi association cleanly and buffers at most one pending capture in PSRAM while waiting for Main ESP32 reachability.
- **mDNS + IP Fallback**: Always show the raw IPv4 address on the local ST7789 display because some Android/Windows browsers do not resolve `.local` mDNS names consistently.
