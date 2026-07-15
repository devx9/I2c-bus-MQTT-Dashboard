/*
 * uart_handler.c  |  IDF v5.1
 *
 * RX GPIO16 ← STM32 PA9  TX   (sensor data lines)
 * TX GPIO17 → STM32 PA10 RX   (control command lines)
 *
 * Packet format RX:
 *   "T:25.30,H:60.20,AX:0.123,AY:-0.045,AZ:9.810,GX:0.12,GY:-0.23,GZ:0.05\r\n"
 *
 * Command format TX (to STM32):
 *   "CMD:LED:1\n"
 *   "CMD:SENSOR:MPU:0\n"
 *   "CMD:INTERVAL:500\n"
 *   "<raw string>\n"
 */

#include "uart_handler.h"
#include "config.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "UART";

/* ── Line accumulator ───────────────────────────────────────────── */
static char   s_buf[512];
static size_t s_buf_idx = 0;

/* ═══════════════════════════════════════════════════════════════════
 *  Init
 * ═══════════════════════════════════════════════════════════════════ */
esp_err_t uart_handler_init(void)
{
    const uart_config_t cfg = {
        .baud_rate  = UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    ESP_ERROR_CHECK(uart_param_config(UART_NUM, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM,
                                  UART_TX_GPIO, UART_RX_GPIO,
                                  UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM, UART_RX_BUF, 0, 0, NULL, 0));

    ESP_LOGI(TAG, "UART%d ready %d baud | RX=GPIO%d TX=GPIO%d",
             UART_NUM, UART_BAUD, UART_RX_GPIO, UART_TX_GPIO);
    return ESP_OK;
}

/* ═══════════════════════════════════════════════════════════════════
 *  Non-blocking read  (call from main loop)
 * ═══════════════════════════════════════════════════════════════════ */
sensor_data_t uart_read_sensor(void)
{
    sensor_data_t d = {0};

    uint8_t ch;
    while (uart_read_bytes(UART_NUM, &ch, 1, 0) == 1) {   /* 0 = no wait */
        if (ch == '\r') continue;

        if (ch == '\n') {
            s_buf[s_buf_idx] = '\0';
            char *line = s_buf;
            size_t len = s_buf_idx;
            s_buf_idx  = 0;

            if (len < 10) continue;   /* too short */

            int n = sscanf(line,
                "T:%f,H:%f,AX:%f,AY:%f,AZ:%f,GX:%f,GY:%f,GZ:%f",
                &d.temp, &d.hum,
                &d.ax,   &d.ay,   &d.az,
                &d.gx,   &d.gy,   &d.gz);

            if (n == 8) {
                d.valid = true;
                ESP_LOGD(TAG, "T=%.2f H=%.2f AX=%.3f AY=%.3f AZ=%.3f "
                              "GX=%.2f GY=%.2f GZ=%.2f",
                         d.temp, d.hum,
                         d.ax, d.ay, d.az,
                         d.gx, d.gy, d.gz);
            } else {
                ESP_LOGW(TAG, "Parse fail (%d/8): %s", n, line);
            }
            return d;

        } else {
            if (s_buf_idx < sizeof(s_buf) - 1)
                s_buf[s_buf_idx++] = (char)ch;
            else
                s_buf_idx = 0;   /* overflow – reset */
        }
    }
    return d;   /* valid=false */
}

/* ═══════════════════════════════════════════════════════════════════
 *  Send command to STM32
 * ═══════════════════════════════════════════════════════════════════ */
void uart_send_cmd(const char *cmd)
{
    char buf[256];
    int  n = snprintf(buf, sizeof(buf), "%s\n", cmd);
    uart_write_bytes(UART_NUM, buf, n);
    ESP_LOGI(TAG, "→ STM32: %s", cmd);
}

void uart_cmd_led(bool on)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "CMD:LED:%d", on ? 1 : 0);
    uart_send_cmd(buf);
}

void uart_cmd_sensor(const char *name, bool on)
{
    char buf[48];
    snprintf(buf, sizeof(buf), "CMD:SENSOR:%s:%d", name, on ? 1 : 0);
    uart_send_cmd(buf);
}

void uart_cmd_interval(uint32_t ms)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "CMD:INTERVAL:%lu", (unsigned long)ms);
    uart_send_cmd(buf);
}
