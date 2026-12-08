# IoT Multi-Sensor Monitoring System

An end-to-end embedded IoT pipeline. An **STM32F103C8T6** reads an **MPU-9250** (IMU) and an **AM2320** (temperature/humidity) over a shared **I2C** bus and streams the data over **UART** to an **ESP32**. The ESP32 handles WiFi provisioning, shows live values on an **OLED**, and publishes everything to an **MQTT** broker. An Android dashboard (MIT App Inventor) shows the data and sends control commands back.

![Hardware setup](docs/images/hardware_setup.jpg)

*Prototype on a breadboard and dotted PCB: ESP32 (left), STM32 Blue Pill (top right), MPU-9250 and AM2320 sensors, SSD1306 OLED (centre).*

---

## Features

- **Sensor acquisition (STM32):** MPU-9250 (accelerometer + gyroscope) and AM2320 (temperature + humidity) on one I2C bus, sent to the ESP32 over UART.
- **Smart WiFi provisioning (ESP32):**
  - SoftAP web portal that scans and lists nearby networks, or SmartConfig (ESP-Touch).
  - 10-second boot window: hold the BOOT button for 2 seconds to force re-provisioning.
  - 90-second fallback to stored default credentials if the portal is not submitted.
  - Credentials saved in NVS, so the device reconnects automatically on later boots.
- **MQTT:** publishes sensor data and status, subscribes to control topics. Primary and fallback broker, plus last-will "offline" status.
- **Remote control:** toggle the STM32 LED, enable/disable each sensor, and change the sampling interval over MQTT.
- **Live OLED display:** sensor values, IP address and link status on a 128×64 SSD1306 (custom driver, no extra library).
- **Android dashboard:** live data and control buttons, built with MIT App Inventor.

---

## System architecture

```
[MPU-9250]──┐
            I2C──[STM32F103C8T6]──UART──[ESP32]──WiFi──[MQTT broker]──[Android app]
[AM2320  ]──┘                              │
                                        [OLED]
```

---

## Hardware

| Component | Role |
|---|---|
| STM32F103C8T6 (Blue Pill) | Reads sensors over I2C, sends data to ESP32 over UART |
| ESP32 Dev Module | WiFi, MQTT, OLED display, UART link to STM32 |
| MPU-9250 | 3-axis accelerometer + 3-axis gyroscope (I2C 0x68) |
| AM2320 | Temperature + humidity (I2C 0x5C) |
| SSD1306 OLED 128×64 | Live status display (I2C 0x3C) |

### Wiring

| Connection | Pins |
|---|---|
| STM32 I2C1 (shared sensor bus) | PB6 → SCL, PB7 → SDA (4.7 kΩ pull-ups to 3.3 V) |
| STM32 → ESP32 (UART, 115200) | PA9 (TX) → GPIO16 (RX), PA10 (RX) ← GPIO17 (TX) |
| ESP32 → OLED (I2C) | GPIO21 → SDA, GPIO22 → SCL |
| STM32 debug (optional) | PA2 (TX) → USB-TTL RX |

---

## UART protocol

STM32 → ESP32, one line per sample:

```
T:25.30,H:60.20,AX:0.123,AY:-0.045,AZ:9.810,GX:0.12,GY:-0.23,GZ:0.05\r\n
```

ESP32 → STM32, command lines:

```
CMD:LED:1
CMD:SENSOR:MPU:0
CMD:INTERVAL:500
```

---

## MQTT topics

| Direction | Topic | Payload |
|---|---|---|
| Publish | `iot/AM` | `{"temp":26.7,"hum":46.1}` |
| Publish | `iot/MPU` | `{"ax":0.10,"ay":0.03,"az":0.94,"gx":0.19,"gy":9.8,"gz":-1.6}` |
| Publish | `iot/status` | `{"status":"online"}` |
| Subscribe | `iot/ctrl/led` | `1` or `0`, toggles the STM32 LED |
| Subscribe | `iot/ctrl/sensor` | `MPU:0`, `MPU:1`, `AM:0`, `AM:1` |
| Subscribe | `iot/ctrl/interval` | sampling interval in ms (100–60000) |
| Subscribe | `iot/ctrl/raw` | any string, forwarded to the STM32 |

> The default brokers are free **public** brokers, so anyone can read these topics. For real use, change the topic prefix in `config.h` or use a private broker.

---

## OLED display

![OLED display](docs/images/oled_display.jpg)

```
Row 0:  [ Sensor Data ]          inverted header
Row 1:  T:29.8C  H:99.4%
Row 2:  AX:0.08  AY:0.03
Row 3:  AZ:0.94
Row 4:  GX:0.6   GY:10.2
Row 5:  GZ:-2.0
Row 6:  W:<ESP32 IP address>
Row 7:  M:OK STM:OK Br:m         MQTT / STM32 link / brightness
```

---

## Android dashboard

Located in `MIT App/`. Install `Live_MQTT_Dashboard.apk` on an Android phone.

| Live data | Broker settings |
|---|---|
| ![Screen 1](MIT%20App/screen-1.jpg) | ![Screen 2](MIT%20App/screen-2.jpg) |

---

## Quick start

### 1. Flash the STM32

1. Open `stm32_firmware/` in **STM32CubeIDE** (File → Open Projects from File System).
2. Build and flash through ST-Link.
3. Without sensors connected, the firmware still sends zero-value packets so you can test the ESP32 side.

### 2. Configure the ESP32

Edit `esp32_monitor/main/config.h`:

```c
#define FALLBACK_SSID   "YourSSID"       // used if the portal is not submitted in 90 s
#define FALLBACK_PASS   "YourPassword"
#define USE_SMARTCONFIG 0                // 0 = SoftAP portal, 1 = SmartConfig app
```

> Do not commit your real WiFi name or password.

### 3. Build and flash the ESP32 (macOS)

```bash
. ~/esp/esp-idf/export.sh        # load ESP-IDF (v5.1 or v5.2)
cd esp32_monitor
idf.py set-target esp32
idf.py build
ls /dev/cu.*                     # find your port
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

### 4. First-boot WiFi setup

1. Connect your phone or laptop to the WiFi network `IoT_Monitor_Setup` (password in `config.h`).
2. Open `http://192.168.4.1` in a browser.
3. Pick your WiFi network, enter the password and press Connect. The device saves it and reboots.

### 5. View the data

Subscribe to `iot/#` in any MQTT client (MQTTX, MQTT Explorer) connected to `broker.emqx.io:1883`, or use the Android app.

---

## Project structure

```
I2c_bus_MQTT_Dashboard/
├── README.md
├── LICENSE
├── .gitignore
├── docs/images/                  hardware and OLED photos
├── MIT App/                      Android dashboard (APK + screenshots)
├── stm32_firmware/               STM32CubeIDE project (STM32F103C8T6)
└── esp32_monitor/                ESP-IDF project
    ├── CMakeLists.txt
    ├── sdkconfig.defaults
    └── main/
        ├── config.h              all settings
        ├── main.c
        ├── wifi_manager.c/h      SoftAP + SmartConfig + NVS
        ├── mqtt_manager.c/h      primary broker + fallback
        ├── oled.c/h              SSD1306 driver
        └── uart_handler.c/h      bidirectional STM32 link
```

---

## Tools

STM32CubeIDE / CubeMX · ESP-IDF v5.1+ · MIT App Inventor · MQTTX

## License

MIT, see [LICENSE](LICENSE).
