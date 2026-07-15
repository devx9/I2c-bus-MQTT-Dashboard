# IoT Multi-Sensor Monitoring System with Intelligent WiFi Provisioning

**Dev Patel · 23EC074 · Epsilon Electronics**

A complete embedded IoT pipeline: MPU-9250 (IMU) and AM2320 (temperature/humidity) sensors communicate over an I2C bus to an STM32F103C8T6, which sends checksum-protected packets over UART to an ESP32. The ESP32 provisions WiFi, drives a real-time OLED display, and publishes sensor data to an MQTT broker — all controllable remotely from a MIT App Inventor Android app.

---

## System Architecture

```
[MPU-9250]──┐
            I2C──[STM32F103C8T6]──UART──[ESP32]──WiFi──[MQTT Broker]──[MIT App]
[AM2320  ]──┘                              │
                                        [OLED]
```

---

## Hardware

| Component | Role |
|---|---|
| STM32F103C8T6 (Blue Pill) | Sensor acquisition via I2C, UART TX to ESP32 |
| ESP32 Dev Module | WiFi, MQTT, OLED display, UART RX from STM32 |
| MPU-9250 | 3-axis accelerometer + 3-axis gyroscope (I2C 0x68) |
| AM2320 | Temperature + humidity (I2C 0x5C) |
| SSD1306 OLED 128×64 | Real-time status display |

### Wiring

**STM32 I2C1 (shared bus)**
- PB6 → SCL (MPU-9250 SCL + AM2320 SCL, with 4.7 kΩ pull-ups to 3.3 V)
- PB7 → SDA (MPU-9250 SDA + AM2320 SDA)

**STM32 → ESP32 UART**
- PA9 (TX) → ESP32 GPIO16 (RX)
- PA10 (RX) → ESP32 GPIO17 (TX)

**ESP32 OLED (I2C0)**
- GPIO21 SDA · GPIO22 SCL

**STM32 Debug (UART2)**
- PA2 TX → USB-TTL RX (for serial monitor on Mac)

---

## ESP32 Features

### Smart WiFi Provisioning
- **Boot window:** 10 seconds after reset — hold the BOOT button for 2 seconds to force re-provisioning.
- **SoftAP portal** (`USE_SMARTCONFIG 0`): Connect to `IoT_Monitor_074` / `12345678`, open `http://192.168.4.1`. The portal scans and lists nearby networks so you can tap to select.
- **SmartConfig** (`USE_SMARTCONFIG 1`): Use the ESP-Touch mobile app.
- **90-second fallback:** If the portal is not submitted within 90 seconds, the device auto-connects to the hardcoded fallback credentials in `config.h`.
- **NVS persistence:** Once credentials are saved, the device connects automatically on every subsequent boot.

### MQTT Topics

| Direction | Topic | Payload |
|---|---|---|
| Publish | `iot/AM` | `{"temp":26.7,"hum":46.1}` |
| Publish | `iot/MPU` | `{"ax":0.10,"ay":0.03,"az":0.94,"gx":0.19,"gy":9.8,"gz":-1.6}` |
| Publish | `iot/status` | `{"status":"online"}` |
| Subscribe | `iot/ctrl/led` | `1` or `0` — toggle STM32 PC13 LED |
| Subscribe | `iot/ctrl/sensor` | `MPU:0`, `MPU:1`, `AM:0`, `AM:1` — enable/disable sensors |
| Subscribe | `iot/ctrl/interval` | `500` — set sampling interval in ms |
| Subscribe | `iot/ctrl/raw` | Any string → forwarded raw to STM32 |

### OLED Display Layout (128×64)

```
Row 0:  [ Sensor Data ]   ← inverted header
Row 1:  T:26.7C  H:46.1%
Row 2:  AX:0.10  AY:0.03
Row 3:  AZ:0.94
Row 4:  GX:0.2  GY:9.8
Row 5:  GZ:-1.6
Row 6:  W:192.168.0.xx
Row 7:  M:OK STM:OK Br:b
```

---

## MIT App Inventor Android App

Located in `MIT App/`. Install `Live_MQTT_Dashboard.apk` on any Android device.

| | |
|---|---|
| ![Screen 1](MIT%20App/screen-1.jpg) | ![Screen 2](MIT%20App/screen-2.jpg) |

The app connects to the same MQTT broker and displays live sensor values. It also has buttons to send control commands (LED toggle, sensor on/off, interval change).

---

## Quick Start

### 1. Flash STM32
Open the STM32 project in STM32CubeIDE. Sensors are on I2C1 (PB6/PB7). If sensors are not connected, the firmware sends all-zero packets — the ESP32 pipeline still works for testing.

### 2. Configure ESP32

Edit `esp32_monitor/main/config.h`:

```c
// Change fallback WiFi (used if portal not submitted in 90 s)
#define FALLBACK_SSID   "YourSSID"
#define FALLBACK_PASS   "YourPassword"

// Change provisioning mode: 0 = SoftAP web portal, 1 = SmartConfig app
#define USE_SMARTCONFIG  0
```

### 3. Build and Flash ESP32

```bash
cd esp32_monitor
idf.py set-target esp32
idf.py build
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

> Requires ESP-IDF v5.1 or v5.2. Find your port with: `ls /dev/cu.*`

### 4. First Boot WiFi Setup

1. Connect your phone/laptop to WiFi `IoT_Monitor_074` (password `12345678`)
2. Open `http://192.168.4.1` in your browser
3. Select your home WiFi from the dropdown and enter the password
4. Click Connect — device saves credentials and reboots

### 5. View Data

Subscribe to `iot/#` on any MQTT client (MQTTx, MQTT Explorer) connected to `broker.emqx.io:1883`. Or install the Android app from `MIT App/`.

---

## Project Structure

```
I2c_bus_MQTT_Dashboard/
├── README.md
├── LICENSE
├── .gitignore
├── MIT App/
│   ├── Live_MQTT_Dashboard.apk   ← install on Android
│   ├── screen-1.jpg
│   └── screen-2.jpg
└── esp32_monitor/                ← ESP-IDF v5.1/5.2 project
    ├── CMakeLists.txt
    ├── sdkconfig.defaults
    └── main/
        ├── CMakeLists.txt
        ├── config.h              ← all settings here
        ├── main.c
        ├── wifi_manager.c/h      ← SoftAP + SmartConfig + NVS
        ├── mqtt_manager.c/h      ← primary broker + fallback
        ├── oled.c/h              ← SSD1306 driver (no lib needed)
        └── uart_handler.c/h     ← bidirectional STM32 UART
```

---

## Dependencies

- [ESP-IDF v5.1+](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/index.html) — all components used are built-in (no idf_component.yml needed)
- STM32CubeIDE + STM32CubeMX for the STM32 side
- MQTT broker: `broker.emqx.io` (free public) or any broker

---

## License

MIT — see [LICENSE](LICENSE).
