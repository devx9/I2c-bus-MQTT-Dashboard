/*
 * ════════════════════════════════════════════════════════════════════
 *  main.c  |  ESP32 IoT Multi-Sensor Monitor  |  IDF v5.1
 *  Dev Patel  |  23EC074  |  Epsilon Electronics
 * ════════════════════════════════════════════════════════════════════
 *
 *  Build & Flash:
 *    idf.py set-target esp32
 *    idf.py build
 *    idf.py -p /dev/ttyUSB0 flash monitor
 *
 *  WiFi:
 *    1st boot → SoftAP "IoT_Monitor_074" + SmartConfig run together
 *    Open http://192.168.4.1  OR  use ESP-Touch app
 *    Credentials saved to NVS → direct connect on next boot
 *
 *  MQTT:
 *    Primary : broker.emqx.io   (90 s window)
 *    Fallback: test.mosquitto.org  (hardcoded)
 *
 *  MQTT Publish Topics:
 *    iot/dev074/env      {"temp":25.3,"hum":60.2}
 *    iot/dev074/imu      {"ax":...,"ay":...,"az":...,"gx":...,"gy":...,"gz":...}
 *    iot/dev074/status   {"status":"online"}
 *
 *  MQTT Subscribe Topics (→ forwarded to STM32 via UART):
 *    iot/dev074/ctrl/led       "0" or "1"
 *    iot/dev074/ctrl/sensor    "MPU:0" / "MPU:1" / "AM:0" / "AM:1"
 *    iot/dev074/ctrl/interval  "500"  (ms, range 100-60000)
 *    iot/dev074/ctrl/raw       any string → sent raw to STM32
 *
 *  OLED layout (128×64, 8 rows of 8 px):
 *    Row 0: [=== Sensor Data ===]  (inverted)
 *    Row 1: T:25.3C  H:60.2%
 *    Row 2: AX:0.12  AY:-0.04
 *    Row 3: AZ:9.81
 *    Row 4: GX:0.1  GY:-0.2
 *    Row 5: GZ:0.05
 *    Row 6: W:192.168.1.xx
 *    Row 7: M:OK STM:OK Br:b
 * ════════════════════════════════════════════════════════════════════
 */

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/gpio.h"

#include "config.h"
#include "wifi_manager.h"
#include "mqtt_manager.h"
#include "oled.h"
#include "uart_handler.h"

static const char *TAG = "Main";

/* ── State ──────────────────────────────────────────────────────── */
static sensor_data_t s_sensor       = {0};
static bool          s_stm32_alive  = false;
static int64_t       s_last_stm32   = 0;   /* esp_timer_get_time() us */
static char          s_ip[20]       = "0.0.0.0";
static char          s_json[256];

/* ═══════════════════════════════════════════════════════════════════
 *  MQTT message callback  → forward to STM32 via UART
 * ═══════════════════════════════════════════════════════════════════ */
/*
 * strip_quotes: removes leading/trailing single or double quotes from src.
 * MQTTx sometimes wraps payloads in quotes → this strips them before parsing.
 * Example: "'MPU:0'" → "MPU:0"   '"1"' → "1"
 */
static void strip_quotes(const char *src, char *dst, size_t dstlen)
{
    if (!src || !dst || dstlen == 0) return;
    size_t len = strlen(src);
    /* Strip leading quote */
    if (len > 0 && (src[0] == '\'' || src[0] == '"')) {
        src++; len--;
    }
    /* Strip trailing quote */
    if (len > 0 && (src[len-1] == '\'' || src[len-1] == '"')) {
        len--;
    }
    size_t copy = (len < dstlen - 1) ? len : dstlen - 1;
    memcpy(dst, src, copy);
    dst[copy] = '\0';
}

static void on_mqtt_message(const char *topic, const char *payload, int plen)
{
    (void)plen;

    /* Strip any surrounding quotes that MQTTx may add */
    char clean[128] = {0};
    strip_quotes(payload, clean, sizeof(clean));
    ESP_LOGI(TAG, "CMD topic=%s payload=[%s] (cleaned from [%s])",
             topic, clean, payload);

    /* Check if payload is JSON format */
    bool is_json = (clean[0] == '{');
    
    /* ── LED ────────────────────────────────────────────────────── */
    if (strcmp(topic, TOPIC_CTRL_LED) == 0) {
        int value = -1;
        
        if (is_json) {
            /* JSON: {"led":"1"} or {"led":1} */
            const char *p = strstr(clean, "\"led\"");
            if (!p) p = strstr(clean, "\"led");
            if (p) {
                p = strchr(p, ':');
                if (p) value = atoi(p + 1);
            }
        } else {
            /* Normal: "0" or "1" */
            value = (strcmp(clean, "0") == 0) ? 0 : (strcmp(clean, "1") == 0) ? 1 : -1;
        }
        
        if (value == 0 || value == 1) {
            uart_cmd_led(value == 1);
            oled_row(5, value ? "CMD:LED ON " : "CMD:LED OFF", false);
        } else {
            ESP_LOGW(TAG, "LED payload must be 0 or 1 (got: %s)", clean);
        }

    /* ── Sensor enable ──────────────────────────────────────────── */
    } else if (strcmp(topic, TOPIC_CTRL_SENSOR) == 0) {
        char name[8] = {0};
        int  state   = -1;
        
        if (is_json) {
            /* JSON: {"mpu":"1"} or {"mpu":1} or {"am":"0"} */
            if (strstr(clean, "\"mpu\"") || strstr(clean, "\"MPU\"")) {
                strcpy(name, "MPU");
                const char *p = strstr(clean, ":");
                if (p) {
                    p++;
                    while (*p == ' ' || *p == '"') p++;
                    state = atoi(p);
                }
            } else if (strstr(clean, "\"am\"") || strstr(clean, "\"AM\"")) {
                strcpy(name, "AM");
                const char *p = strstr(clean, ":");
                if (p) {
                    p++;
                    while (*p == ' ' || *p == '"') p++;
                    state = atoi(p);
                }
            }
        } else {
            /* Normal: MPU:0  MPU:1  AM:0  AM:1 */
            sscanf(clean, "%7[^:]:%d", name, &state);
        }
        
        if (strlen(name) > 0 && state >= 0) {
            uart_cmd_sensor(name, state == 1);
            char row[22];
            snprintf(row, sizeof(row), "CMD:SNS:%s:%s",
                     name, state ? "ON" : "OFF");
            oled_row(5, row, false);
        } else {
            ESP_LOGW(TAG, "Sensor format: MPU:0/1, AM:0/1 or {\"mpu\":0/1}, {\"am\":0/1} (got: %s)", clean);
        }

    /* ── Sample interval ────────────────────────────────────────── */
    } else if (strcmp(topic, TOPIC_CTRL_INTERVAL) == 0) {
        uint32_t ms = 0;
        
        if (is_json) {
            /* JSON: {"interval":500} */
            const char *p = strstr(clean, ":");
            if (p) ms = (uint32_t)atoi(p + 1);
        } else {
            /* Normal: "500" */
            ms = (uint32_t)atoi(clean);
        }
        
        if (ms >= 100 && ms <= 60000) {
            uart_cmd_interval(ms);
            char row[22];
            snprintf(row, sizeof(row), "CMD:INTV:%lums", (unsigned long)ms);
            oled_row(5, row, false);
        } else {
            ESP_LOGW(TAG, "Interval must be 100-60000 ms (got: %s)", clean);
        }

    /* ── Raw passthrough ────────────────────────────────────────── */
    } else if (strcmp(topic, TOPIC_CTRL_RAW) == 0) {
        uart_send_cmd(clean);
        char row[22];
        snprintf(row, sizeof(row), "RAW>%.14s", clean);
        oled_row(5, row, false);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 *  app_main
 * ═══════════════════════════════════════════════════════════════════ */
void app_main(void)
{
    ESP_LOGI(TAG, "═══ ESP32 IoT Monitor  |  IDF v5.1 ═══");
    ESP_LOGI(TAG, "Dev Patel  |  23EC074  |  Epsilon Electronics");

    /* ── 1. OLED ────────────────────────────────────────────────── */
    if (oled_init() != ESP_OK) {
        ESP_LOGW(TAG, "OLED not found – continuing without display");
    }
    oled_boot("Booting...", NULL);

    /* ── 2. UART ────────────────────────────────────────────────── */
    ESP_ERROR_CHECK(uart_handler_init());

    /* ── 3. WiFi Manager Init (blocks until connected) ──────────── */
    oled_boot("WiFi connecting", SOFTAP_SSID);
    ESP_LOGI(TAG, "Starting WiFi manager...");
    ESP_ERROR_CHECK(wifi_manager_init());   /* blocks until connected */

    wifi_manager_get_ip(s_ip, sizeof(s_ip));
    ESP_LOGI(TAG, "WiFi OK  IP=%s", s_ip);
    oled_boot("WiFi OK!", s_ip);
    vTaskDelay(pdMS_TO_TICKS(700));

    /* ── 5. MQTT ────────────────────────────────────────────────── */
    oled_boot("MQTT connecting", MQTT_URI_PRIMARY);
    ESP_LOGI(TAG, "Starting MQTT manager (primary 90s → fallback)...");
    mqtt_manager_init(on_mqtt_message);   /* 90s primary → fallback */

    if (mqtt_manager_connected()) {
        ESP_LOGI(TAG, "MQTT OK  broker=%s", mqtt_manager_active_broker());
        oled_boot("MQTT OK", mqtt_manager_active_broker());
    } else {
        ESP_LOGW(TAG, "MQTT offline – will retry in background");
        oled_boot("MQTT offline", "retrying...");
    }
    vTaskDelay(pdMS_TO_TICKS(700));

    /* ── 6. Ready ───────────────────────────────────────────────── */
    oled_clear();
    oled_row(0, " Sensor Data ", true);
    oled_row(1, "Waiting STM32...", false);
    wifi_manager_get_ip(s_ip, sizeof(s_ip));
    oled_status(s_ip, mqtt_manager_connected(), false, 
                mqtt_manager_active_broker()[0]);

    ESP_LOGI(TAG, "Main loop started");

    /* ── 7. Main loop ───────────────────────────────────────────── */
    int64_t last_status_us = 0;

    while (1) {
        /* ── Read UART (non-blocking) ───────────────────────────── */
        sensor_data_t fresh = uart_read_sensor();

        if (fresh.valid) {
            s_sensor      = fresh;
            s_stm32_alive = true;
            s_last_stm32  = esp_timer_get_time();   /* microseconds */

            /* Update OLED sensor rows 0-5 */
            oled_sensors(s_sensor.temp, s_sensor.hum,
                         s_sensor.ax,  s_sensor.ay, s_sensor.az,
                         s_sensor.gx,  s_sensor.gy, s_sensor.gz);

            /* Publish ENV */
            snprintf(s_json, sizeof(s_json),
                     "{\"temp\":%.2f,\"hum\":%.2f}",
                     s_sensor.temp, s_sensor.hum);
            mqtt_manager_publish(TOPIC_ENV, s_json, 1, 0);

            /* Publish IMU */
            snprintf(s_json, sizeof(s_json),
                     "{\"ax\":%.3f,\"ay\":%.3f,\"az\":%.3f,"
                      "\"gx\":%.2f,\"gy\":%.2f,\"gz\":%.2f}",
                     s_sensor.ax, s_sensor.ay, s_sensor.az,
                     s_sensor.gx, s_sensor.gy, s_sensor.gz);
            mqtt_manager_publish(TOPIC_IMU, s_json, 1, 0);
        }

        /* ── STM32 alive check (5 s silence = dead) ─────────────── */
        if (s_stm32_alive) {
            int64_t now = esp_timer_get_time();
            if ((now - s_last_stm32) > 5000000LL) {   /* 5 s in µs */
                s_stm32_alive = false;
                oled_row(1, "STM32: no data!", false);
                ESP_LOGW(TAG, "STM32 silent >5 s");
            }
        }

        /* ── Status bar update every 3 s ────────────────────────── */
        int64_t now = esp_timer_get_time();
        if ((now - last_status_us) > 3000000LL) {
            last_status_us = now;
            wifi_manager_get_ip(s_ip, sizeof(s_ip));
            oled_status(s_ip,
                        mqtt_manager_connected(),
                        s_stm32_alive,
                        mqtt_manager_active_broker()[0]);
        }

        vTaskDelay(pdMS_TO_TICKS(10));   /* yield */
    }
}
