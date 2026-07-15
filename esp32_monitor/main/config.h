#pragma once

/* ═══════════════════════════════════════════════════════════════════
 *  config.h  |  ESP32 IoT Monitor  |  IDF v5.1
 *  Dev Patel  |  23EC074  |  Epsilon Electronics
 * ═══════════════════════════════════════════════════════════════════ */

/* ── WiFi Provisioning Mode ─────────────────────────────────────────
 *   0 = SoftAP only  → open http://192.168.4.1 to enter credentials
 *   1 = SmartConfig  → use ESP-Touch mobile app
 * ─────────────────────────────────────────────────────────────────── */
#define USE_SMARTCONFIG   0

/* ── Boot Button (GPIO0) Configuration ──────────────────────────────── */
#define BOOT_BUTTON_GPIO              0
#define BOOT_BUTTON_HOLD_TIME_MS      2000   /* 2 seconds to trigger config mode */
#define BOOT_MODE_WINDOW_MS           10000  /* 10 second window after boot */
#define BOOT_BUTTON_DEBOUNCE_MS       50

/* ── WiFi SoftAP (used when USE_SMARTCONFIG = 0) ─────────────────── */
#define SOFTAP_SSID              "IoT_Monitor_074"
#define SOFTAP_PASS              "12345678"
#define SOFTAP_CHANNEL           1
#define SOFTAP_MAX_CONN          4

/* ── WiFi Timeouts (ms) ──────────────────────────────────────────── */
#define WIFI_STA_CONNECT_TIMEOUT  15000
#define WIFI_PROV_TIMEOUT         90000   /* 90 sec: after timeout, use fallback */

/* ── WiFi Fallback Credentials (hardcoded, used after 90s provisioning timeout) */
#define FALLBACK_SSID             "YourSSID"    /* Change to your WiFi SSID */
#define FALLBACK_PASS             "YourPassword"        /* Change to your WiFi password */

/* ── MQTT Primary Broker ─────────────────────────────────────────── */
#define MQTT_URI_PRIMARY         "mqtt://broker.emqx.io:1883"
#define MQTT_CONNECT_TIMEOUT_MS   90000

/* ── MQTT Fallback (hardcoded) ───────────────────────────────────── */
#define MQTT_URI_FALLBACK        "mqtt://test.mosquitto.org:1883"

/* ── MQTT Session ────────────────────────────────────────────────── */
#define MQTT_CLIENT_ID           "ESP32_IoT_074"
#define MQTT_KEEPALIVE           60

/* ── MQTT Topics – Publish ───────────────────────────────────────── */
#define TOPIC_ENV                "iot/AM"
#define TOPIC_IMU                "iot/MPU"
#define TOPIC_STATUS             "iot/status"

/* ── MQTT Topics – Subscribe ─────────────────────────────────────── */
#define TOPIC_CTRL_LED           "iot/ctrl/led"
#define TOPIC_CTRL_SENSOR        "iot/ctrl/sensor"
#define TOPIC_CTRL_INTERVAL      "iot/ctrl/interval"
#define TOPIC_CTRL_RAW           "iot/ctrl/raw"

/* ── UART ────────────────────────────────────────────────────────── */
#define UART_NUM                 UART_NUM_2
#define UART_BAUD                115200
#define UART_RX_GPIO             16
#define UART_TX_GPIO             17
#define UART_RX_BUF              1024

/* ── OLED SSD1306 ────────────────────────────────────────────────── */
#define OLED_I2C_NUM             I2C_NUM_0
#define OLED_SDA_GPIO            21
#define OLED_SCL_GPIO            22
#define OLED_I2C_ADDR            0x3C
#define OLED_I2C_FREQ_HZ         400000
#define OLED_WIDTH               128
#define OLED_HEIGHT              64

/* ── Onboard LED (GPIO2) – WiFi status indicator ─────────────────
 *   Blinking  → SoftAP / SmartConfig / provisioning mode
 *   Solid ON  → Connected to WiFi
 *   OFF       → No WiFi at all
 * ─────────────────────────────────────────────────────────────────── */
#define WIFI_LED_GPIO            2
#define WIFI_LED_BLINK_MS        300   /* blink half-period in ms */

/* ── NVS ─────────────────────────────────────────────────────────── */
#define NVS_NAMESPACE            "wifi_cfg"
