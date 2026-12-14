# ESP32 Standalone Ranging Project (2 Classic ESP32s + OLED)

A completely standalone, zero-Wi-Fi-router ranging setup using two **Classic ESP32** boards communicating directly over **ESP-NOW**, with live distance, RSSI, signal bar, and link RTT shown on a **0.96" SSD1306 I²C OLED** attached to the Beacon.


## Hardware 
- esp32-s3
- esp32 mini-devkit
- adafruit oled 0.96'

## Project Structure

```text
esp32-ranging-project/
├── README.md
└── firmware/
    ├── esp32-beacon/            # ESP32 #1 (PlatformIO) - Receiver + SSD1306 OLED Display
    │   ├── platformio.ini
    │   └── src/main.cpp
    └── esp32-scanner/           # ESP32 #2 (PlatformIO) - Standalone ESP-NOW Transmitter
        ├── platformio.ini
        └── src/main.cpp
```

## Hardware Wiring (Beacon — 0.96" SSD1306 I²C OLED)

Connect the 4-pin I²C OLED display to **ESP32 #1 (`esp32-beacon`)**:

| OLED Pin | Classic ESP32 Pin |
| :--- | :--- |
| **VCC** | `3.3V` |
| **GND** | `GND` |
| **SDA** | `GPIO 21` |
| **SCL** | `GPIO 22` |

*(Default I²C address is `0x3C`. If your OLED uses `0x3D`, update `OLED_I2C_ADDR` in `firmware/esp32-beacon/src/main.cpp`.)*

---

## Quick Start (Zero Configuration Needed)

No Wi-Fi router, SSID, password, or MAC copy-pasting is required—both boards talk directly over **ESP-NOW Channel 1**.

1. **Flash ESP32 #1 (`firmware/esp32-beacon`):**
   - Open `firmware/esp32-beacon` in VS Code with **PlatformIO**.
   - Build and upload. PlatformIO automatically installs `Adafruit SSD1306` and `Adafruit GFX Library`.
   - The OLED will show **`Waiting for Scanner`**.
2. **Flash ESP32 #2 (`firmware/esp32-scanner`):**
   - Open `firmware/esp32-scanner` in VS Code with **PlatformIO**.
   - Build and upload.
3. **Power both boards:**
   - The Beacon OLED immediately displays:
     - **Estimated Distance (`X.XX m`)** and **Zone** (`IMMEDIATE`, `NEAR`, `MID`, `FAR`)
     - **Signal Strength Bar**
     - **Smoothed RSSI (`dBm`)** and **ESP-NOW RTT (`us`)**

---

## Calibrating Distance

In `firmware/esp32-beacon/src/main.cpp`:
1. Place both ESP32 boards **1.0 meter apart** with clear line-of-sight and read the RSSI shown on the OLED or Serial Monitor (`115200` baud).
2. Set `RSSI_AT_1M` to that reading (default `-59.0f`).
3. Adjust `PATH_LOSS_N` for your environment (`2.0f` outdoors, `2.5f–3.5f` indoors with walls).
