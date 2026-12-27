# Hardware Connections & Electrical Validation

This document maps the verified project Bill of Materials (BOM), electrical constraints, critical safety fixes, and exact GPIO wiring for both ESP32 boards.

---

## 1. Critical Electrical & Power Findings (Mandatory Review)

### 1.1 Missing 3S Battery Management & Charging Hardware
The BOM lists:
- `3 × ICR 18650 Li-ion Cells` (`3.7 V`, labeled `6800mAh` UltraFire Red)
- `1 × 18650 Battery Holder (3-Slot)`
- `1 × XL4015 Adjustable DC-DC Buck Converter (5 A)`
- `1 × Round Rocker Switch ON/OFF`

**Critical Findings:**
1. **No 3S BMS**: Three 18650 cells in series (`9.0 V – 12.6 V`) **must not** be operated without a **3S balanced Li-ion BMS (10 A–20 A)** and an inline fuse. Without a BMS, uneven cell discharge causes irreversible cell damage, reverse-charging, and fire risk.
2. **No 3S Charger**: Neither the battery holder nor the XL4015 buck converter (unless specifically wired as a CC/CV charger from a higher input) is a balanced 3S charger. Use a dedicated **12.6 V 3S CC/CV Li-ion charger** connected through the 3S BMS.
3. **Cell Capacity & Peak Sag**: Generic high-label ("6800 mAh") 18650 cells typically exhibit high internal resistance and far lower real capacity (`~500–1200 mAh`). Always add **bulk capacitance (`470–1000 µF` electrolytic + `100 nF` ceramic)** on the `5.0 V` rail right next to the ESP32-CAM and Main ESP32 to survive Wi-Fi + OV2640 peak current bursts without brownouts.

### 1.2 Power Rail Architecture: XL4015 vs MB102 Breadboard Modules
- **Do NOT power the ESP32-CAM, Main ESP32, or LEDs from an MB102 barrel jack fed by `12.6 V`!** MB102 modules use linear AMS1117 regulators (~700–800 mA max *at low voltage drop*). Dropping `12.6 V → 5.0 V` across an AMS1117 dissipates `7.6 V × I`, causing thermal shutdown above `~200 mA`.
- **Peak `5 V` System Load**:
  - Main ESP32 Wi-Fi TX bursts: `~350–500 mA`
  - ESP32-CAM Wi-Fi + OV2640 capture bursts: `~400–600 mA`
  - 12× Straw Hat White LEDs (`100 Ω` each on `5 V`, `Vf ≈ 3.2 V`): `12 × 18 mA ≈ 216 mA`
  - ST7789 backlight + HX711: `~40–60 mA`
  - **Combined peak > 1.2–1.5 A** — beyond MB102 limits, easily handled by the **XL4015 (5 A)**.

**Recommended Safe Power Topology:**
```text
[3× 18650 in 3S Holder] -> [3S Balanced BMS] -> [Fuse] -> [Rocker Switch]
                                                               |
                                                      [XL4015 Buck]
                                                 (Adjust to 5.00 V BEFORE
                                                  connecting any boards!)
                                                               |
                                              [WAGO SPL-82 5V / GND Bus]
                                       +---------------+---------------+
                                       |               |               |
                              [Main ESP32 5V/VIN] [ESP32-CAM 5V] [12× LED +100Ω]
                              (Onboard 3.3V reg    (+470uF+100nF   (Low-side switched
                               feeds low-current    decoupling)     by 2× IRLZ44Z)
                               ST7789/HX711/MC31)
```

> [!WARNING]
> Before connecting either ESP32, adjust the XL4015 potentiometer with the output disconnected and confirm **`5.00 V ± 0.05 V`** using a multimeter. Never supply `> 5.5 V` to the ESP32 `VIN/5V` pins or `> 3.6 V` to any GPIO.

### 1.3 Software-Visible Power Telemetry
No voltage divider or INA219 current sensor is included in the BOM. Firmware **must** report `power.monitoring_available = false` and must **never** fabricate battery percentage or voltage readings. Optional `GPIO 35` (`ADC1`) support is reserved for future resistor-divider wiring.

---

## 2. Main ESP32 GPIO Pinout (CH340 USB-C, ESP32-WROOM-32)

All pins selected below exist on **both 30-pin and 38-pin** ESP32-WROOM-32 DevKit boards and completely avoid internal flash (`6–11`), USB-UART (`1, 3`), and unsafe strapping pins (`0, 2, 12, 15`).

| Subsystem | Module Pin | Main ESP32 GPIO | Direction | Wiring & Electrical Notes |
|---|---|---|---|---|
| **ST7789 1.47" TFT** *(8-pin, 172×320)* | `VCC` | `3V3` | Power | Solder header pins onto module; verify 3.3 V logic |
| | `GND` | `GND` | Ground | Common logic ground |
| | `SCL` (SCK) | **GPIO 18** | Out (VSPI) | Hardware SPI clock |
| | `SDA` (MOSI) | **GPIO 23** | Out (VSPI) | Hardware SPI data |
| | `CS` | **GPIO 5** | Out | Chip Select (safe HIGH at boot; configurable `-1` if unused) |
| | `DC` | **GPIO 26** | Out | Data/Command select |
| | `RES` (RST) | **GPIO 25** | Out | Hardware reset |
| | `BLK` | **GPIO 27** | Out (PWM) | LEDC backlight brightness control |
| **HX711 Load Cell Amp** | `VCC` / `VDD` | `3V3` *(or see §3.1)* | Power | **See §3.1 for 5 V vs 3.3 V DOUT protection!** |
| | `GND` | `GND` | Ground | Keep analog ground clean (away from MOSFET return) |
| | `DT` (`DOUT`) | **GPIO 34** | In (Input-only) | Push-pull data from HX711; **must not exceed 3.3 V** |
| | `SCK` (`PD_SCK`) | **GPIO 32** | Out | Clock pulses (25 pulses = Gain 128 Ch A) |
| **MC-31 Reed Switch** *(Normally Open)* | Lead A | **GPIO 33** | In (`INPUT_PULLUP`) | Add external **10 kΩ** pull-up to `3V3` (from BOM) |
| | Lead B | `GND` | Ground | Open = HIGH (drawer open), Closed = LOW (drawer closed) |
| **LED Bank 1 (6× White LEDs)** | Gate via **220 Ω** | **GPIO 13** | Out (PWM) | Add **10 kΩ** Gate-to-GND pull-down resistor |
| **LED Bank 2 (6× White LEDs)** | Gate via **220 Ω** | **GPIO 4** | Out (PWM) | Add **10 kΩ** Gate-to-GND pull-down resistor |
| *Reserved I2C Bus* | `SDA` / `SCL` | **GPIO 21 / 22** | — | Free for future I2C sensors (INA219, MCP23017, NAU7802) |
| *Reserved Battery ADC* | `ADC1_CH7` | **GPIO 35** | — | Free for optional voltage divider (disabled by default) |
| *Reserved UART2 / CAN* | `RX2 / TX2` | **GPIO 16 / 17** | — | Free for future TWAI/CAN transceiver or serial bus |

---

## 3. Component-Specific Wiring Notes

### 3.1 HX711 & 5 kg Straight-Bar Load Cell
- **Load Cell Wire Colors (Standard 4-wire, verify with multimeter!)**:
  - `Red` → `E+` (Excitation +)
  - `Black` → `E-` (Excitation -)
  - `White` → `A-` (Signal -)
  - `Green` → `A+` (Signal +)
  - Route through the **10×10 mm Cable Drag Chain** using the **4-pin JST XH / KF308** connector if the HX711 sits outside the moving drawer, or keep HX711 mounted right next to the load cell and route shielded `VCC/GND/DT/SCK` (preferred — shorter analog millivolt wires = far less noise!).
- **3.3 V Logic Protection (`DOUT` to `GPIO 34`)**:
  - **If your HX711 module has separate `VCC` and `VDD` pins**: Connect `VCC = 5 V` (excitation) and `VDD = 3.3 V` (logic). Safe!
  - **If your HX711 module has only a single `VCC` pin**:
    - Option A (Try first): Power `HX711 VCC` from `3.3 V`. Verify `E+` excitation voltage with a multimeter (`>= 2.6 V` stable). If `E+` drops or readings drift noisily, use Option B.
    - Option B: Power `HX711 VCC` from `5.0 V`, and place a **resistive voltage divider** on `DOUT` (`10 kΩ` series from `DOUT` to `GPIO 34` + `10 kΩ` or `2 × 10 kΩ` parallel/series to give `~2.5–3.3 V`; specifically `10 kΩ` top + `20 kΩ` bottom = `3.33 V`, or with BOM `10 kΩ` resistors: `10 kΩ` top + `2×10 kΩ` in series = `20 kΩ` bottom → `5.0 × 20/30 = 3.33 V`!).
- **Green HX711 PCB Check**: Some inexpensive green HX711 PCBs leave `E-` disconnected from `GND` due to missing via stitching; verify `E-` to `GND` resistance is near `0 Ω` with a multimeter before testing.

### 3.2 LED Lighting (12× White 5 mm Straw Hat LEDs + 2× IRLZ44Z)
Wire **two identical 6-LED low-side switched channels** using your BOM resistors (`100 Ω 0.25 W`, `220 Ω 0.5 W`, `10 kΩ 1 W`):

```text
          +5.0V (from XL4015 / WAGO bus)
            |
     +------+------+------+------+------+------+
     |      |      |      |      |      |      |
   [100Ω] [100Ω] [100Ω] [100Ω] [100Ω] [100Ω]   (6× 0.25W resistors)
     |      |      |      |      |      |
    LED1   LED2   LED3   LED4   LED5   LED6     (Anode + to resistor,
     |      |      |      |      |      |       Cathode - flat/short leg down)
     +------+------+------+------+------+
                          |
                        Drain (D - center pin)
ESP32 GPIO 13 ---[220Ω]---+--- Gate (G - left pin, front view)
                          |
                       [10kΩ]
                          |
                        Source (S - right pin) ---> GND (Power Bus Star Ground)
```
- Duplicate identically for **Bank 2** on **GPIO 4**.
- Current check: `(5.0 V - 3.2 V) / 100 Ω = 18 mA` per LED (`108 mA` per bank, `216 mA` total; `0.032 W` per `100 Ω` resistor — safe continuous operation).
- Keep the MOSFET **Source (`GND`)** return path routed directly to the XL4015/WAGO ground bus, **not** daisy-chained through the HX711 ground wire.

### 3.3 ESP32-CAM (AI-Thinker) + Wide-Angle 160° OV2640 + ESP32-CAM-MB
- **Camera Module Swap**: Carefully lift the black ZIF latch on the ESP32-CAM, insert the **24-pin 75 mm 160° wide-angle OV2640** ribbon with gold contacts facing **down/toward PCB** (matching the original camera orientation), and close the latch evenly.
- **Fixed AI-Thinker Camera GPIOs (Do not connect external wires to these)**:
  - `PWDN=32`, `RESET=-1`, `XCLK=0`, `SIOD=26`, `SIOC=27`, `D7..D0=35,34,39,36,21,19,18,5`, `VSYNC=25`, `HREF=23`, `PCLK=22`.
  - Onboard High-Power White Flash: `GPIO 4` (kept OFF by default to prevent glare in the 160° lens; drawer Straw Hat LEDs provide diffuse lighting).
  - Onboard Red Status LED: `GPIO 33` (active LOW — indicates Wi-Fi/heartbeat/upload state).
- **Programming vs Runtime**:
  - Snap onto **ESP32-CAM-MB** Micro-USB shield for flashing & serial monitoring (`UART0` on `GPIO 1/3`).
  - For standalone drawer deployment, remove from `ESP32-CAM-MB` (or power cleanly via `5V` and `GND` pins from the XL4015 `5.0 V` WAGO bus with **`470–1000 µF` + `100 nF`** decoupling capacitors directly at the `5V`/`GND` header).
- **Optical Mounting**: Because the OV2640 has a **160° wide-angle lens**, mount it centered above the drawer (inside the upper bay or angled frame) where the drawer stops reliably while open, and position the 12 LEDs facing **downward/inward away from direct line-of-sight into the lens**.
