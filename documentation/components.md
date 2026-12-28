# Project Components List (Bill of Materials)

This document is the single source of truth for the hardware components listed for the **Smart Storage and Inventory Management System (Dargy)** project. Reference this file when generating reports, cost breakdowns, or documentation so component names, quantities, per-drawer scaling rules, and prices stay accurate.

## Active Hardware Configuration (Current Build)

Use this configuration for all reports and documentation:

- **Camera:** **Standard OV2640** camera module (NOT wide-angle / 160°).
- **Display:** **None** — no TFT / ST7789 display is used.
- **Weight Sensor:** **Not used for now** — the Full-Bridge Straight Bar Load Cell is listed in the purchased BOM below, but is **not currently active/used** in the build.

---

## Summary

- **Total Line Items:** 24
- **Total Purchased Cost (all listed items):** **EGP 1,639.19**
- **Active Cost (excluding unused Load Cell):** **EGP 1,505.00**
- **Per-Drawer Components (`1 per drawer`):**
  - Cable Drag Chain (`EGP 250.00` each) — *active*
  - Magnetic Reed Switch or Hall Sensor (`EGP 50.00` each) — *active*
  - Full-Bridge Straight Bar Load Cell (`EGP 134.19` each) — *not used for now*
  - *Active per-drawer subtotal:* **EGP 300.00 / drawer** (*EGP 434.19 / drawer* if load cell is enabled later)
- **System / Shared / Consumable Items:** All other 21 line items (**EGP 1,205.00**)

---

## Full Components Table

| Quantity Rule | Quantity | Name | Description | Unit Price | Price × Quantity | Link |
| :--- | :---: | :--- | :--- | ---: | ---: | :--- |
| 1 | 1 | Microcontroller (ESP32) | Monitors sensors, collects data, and controls automation. | EGP 350.00 | EGP 350.00 | [ESP32 Development Board (WIFI and Bluetooth) with Ch340 USB Type-C](https://mostelectronic.com/shop/arduino-development-boards/esp32-development-board-wifi-and-bluetooth-with-ch340-usb-type-c) |
| 3 | 3 | ICR 18650 Li-ion Cells | Rechargeable batteries used to power the system. | EGP 45.00 | EGP 135.00 | [Rechargeable Li-ion Battery 18650 (3.7V ,6800mAh) UltraFire- RED](https://mostelectronic.com/shop/batteries-accessories/rechargeable-batteries/rechargeable-li-ion-battery-18650-3-7v-6800mah-ultrafire-red) |
| 1 | 1 | On/Off Switch | Allows the system to be switched on and off manually. | EGP 8.00 | EGP 8.00 | [Round Rocker Switch ON/OFF 2Pin](https://mostelectronic.com/shop/components/round-rocker-switch-on-off-2pin) |
| 1 per drawer | 1 | Cable Drag Chain | Guides cables during drawer movement. | EGP 250.00 | EGP 250.00 | [Cable Drag Chain 10x10MM](https://mostelectronic.com/shop/cnc-3d-printer-parts/cable-drag-chain-10x10mm) |
| 1 per drawer | 1 | Full-Bridge Straight Bar Load Cell | Measures the weight of the contents in each drawer. *(Not used for now)* | EGP 134.19 | EGP 134.19 | [Load Cell 5kg Straight Bar Weight Sensor](https://mostelectronic.com/shop/sensors/load-cell-5kg-straight-bar-weight-sensor) |
| 2 | 2 | Breadboard Power Supply | Supplies regulated 3.3V or 5V power to circuits. | EGP 49.50 | EGP 99.00 | [MB102 Breadboard Power Supply Module 3.3V/5V](https://mostelectronic.com/shop/read-boards-accessories/breadboard-power-supply-module-3-3v-5v-dual-output/) |
| 1 | 1 | DC-DC Buck Converter | Regulates battery voltage to the required operating voltage. | EGP 160.00 | EGP 160.00 | [XL4015 Adjustable DC-DC Step-Down Module with Display 5A 75W](https://mostelectronic.com/shop/dc-ac-converters/xl4015-adjustable-dc-dc-step-down-module-with-display-5a-75w) |
| 2 | 2 | Wire Connector (2 In 8 Out) | Distributes two input connections to eight outputs. | EGP 45.00 | EGP 90.00 | [WAGO SPL-82 Panel-Mount Wire Connector 2 In 8 Out](https://mostelectronic.com/shop/connectors/wago-spl-82-panel-mount-wire-connector-2-in-8-out) |
| 1 | 1 | Parallel Wire Connector 5 Pin | Distributes one input connection to four outputs. | EGP 11.00 | EGP 11.00 | [WAGO PCT-215 Parallel Wire Connector 5 Pin](https://mostelectronic.com/shop/connectors/wago-pct-215-parallel-wire-connector-5-pin) |
| 3 | 3 | Male DC Jack Adapter with Terminal Block | Provides a DC power connection through screw terminals. | EGP 7.00 | EGP 21.00 | [Male DC Jack Adapter with Terminal Block](https://lampatronics.com/product/screw-terminal-block-to-male-dc-power-adapter-2-1mm-plug) |
| 1 | 1 | Female DC Jack Adapter with Terminal Block | Provides a DC power input through screw terminals. | EGP 6.00 | EGP 6.00 | [Female DC Jack Adapter with Terminal Block](https://lampatronics.com/product/screw-terminal-block-to-female-dc-power-adapter-2-1mm-plug) |
| 3 | 3 | Breadboard | Allows circuit connections without soldering. | EGP 35.00 | EGP 105.00 | [Breadboard 830 Point Splitted Power Rails](https://lampatronics.com/product/breadboard-soldless-830-tie-points) |
| 12 | 12 | LED Straw Hat | Illuminates drawer contents for better visibility. | EGP 0.75 | EGP 9.00 | [LED Straw Hat 5mm White Super Bright (1590-2225mcd)](https://lampatronics.com/product/ld-58-led-straw-hat-5mm-white-super-bright-1400-1600mcd) |
| 1 per drawer | 1 | Magnetic Reed Switch or Hall Sensor | Detects whether the drawer is open or closed. | EGP 50.00 | EGP 50.00 | [[MD-239] Magnetic Switch Door Sensor (MC-38)](https://lampatronics.com/product/md-239-magnetic-switch-door-sensor-mc-38) |
| 1 | 1 | PVC Insulating Tape | — | EGP 15.00 | EGP 15.00 | [PVC Insulating Tape 0.13mm x 18mm x 10Yard](https://lampatronics.com/product/pvc-insulating-tape-0-13mm-x-18mm-x-10yard) |
| 5 | 5 | Resistor 10kΩ | Stabilizes electronic signals using pull-up or pull-down resistance. | EGP 0.50 | EGP 2.50 | [Carbon Resistor 10KΩ 1W Through Hole](https://lampatronics.com/product/c-116-resistor-10k-ohm---1w-1pcs) |
| 20 | 20 | Resistor 100Ω | Limits current in LED circuits. | EGP 0.15 | EGP 3.00 | [Carbon Resistor 100Ω 0.25W Through Hole](https://lampatronics.com/product/10c-432-resistor-100-ohm---1-4w-10pcs) |
| 10 | 10 | Resistor 220Ω | Protects MOSFET gate-control signals. | EGP 0.25 | EGP 2.50 | [Carbon Resistor 220Ω 0.5W Through Hole](https://lampatronics.com/product/c-208-resistor-220-ohm---1-2w-1pcs) |
| 30 | 30 | Jumper Wire (Male To Female Pin) | Used to connect ESP32 pins to sensors and modules. | EGP 0.90 | EGP 27.00 | [Jumper Wire 30 cm (Male To Female Pin)](https://lampatronics.com/product/jumper-wire-30cm-male-to-female-1-wire) |
| 30 | 30 | Jumper Wire (Female To Female Pin) | Used to connect module-to-module or pin headers without breadboard. | EGP 0.90 | EGP 27.00 | [Jumper Wire 30 cm (Female To Female Pin)](https://lampatronics.com/product/jumper-wire-30cm-female-to-female-1-wire) |
| 30 | 30 | Jumper Wire (Male to Male Pin) | Used for breadboard connections and internal circuit wiring. | EGP 0.90 | EGP 27.00 | [Jumper Wire 30 cm (Male to Male Pin)](https://lampatronics.com/product/jumper-wire-30cm-male-to-male-1-wire) |
| 1 | 1 | Jumper Wires 22AWG (65Pcs) | Provides general electrical connections. | EGP 42.00 | EGP 42.00 | [Connecting Jumper Wires for Bread Board & Arduino (65 Wire) 22AWG](https://lampatronics.com/product/connecting-jumper-wires-for-bread-board-arduino-65-wire-22awg) |
| 1 | 1 | Battery Holder (3x18650) | Holds the battery cells securely. | EGP 15.00 | EGP 15.00 | [Battery Holder (3x18650)](https://lampatronics.com/product/battery-holder-3x18650) |
| 1 | 1 | Double Face Tape | Used for mounting components securely in the project setup. | EGP 50.00 | EGP 50.00 | [Evergreen Clear Nano Double Face Mounting Adhesive Tape Transparent (24mm Wide x 3M )](https://lampatronics.com/product/evergreen-clear-nano-double-face-mounting-adhesive-tape-transparent-24mm-wide-x-3m) |
| | | **Total** | | | **EGP 1,639.19** | |

---

## Notes for Reports & Documentation

- **Do NOT describe:** a wide-angle / 160° camera, a local TFT / ST7789 display, or active weight sensing in the current build.
- **Single-use vs. reusable / scaling rules:** Follow the **Quantity Rule** column exactly when computing costs for multi-drawer builds: only items marked `1 per drawer` scale linearly per drawer (at the quantities shown here for a 1-drawer build).
- **Model discrepancy:** The linked magnetic switch in this BOM is **[MD-239] Magnetic Switch Door Sensor (MC-38)**. Earlier docs in this repository mention `MC-31`; verify which physical switch is installed before finalizing reports.
- **Items outside this list:** Modules referenced in firmware/docs (such as the standard ESP32-CAM OV2640, HX711 amplifier, and IRLZ44Z MOSFETs) and safety items (such as a 3S BMS and charger) are **not** listed in the table above. Do not include their prices or assume they are part of this BOM total unless added here.
