#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

/* Packet from STM32:
 * "T:25.30,H:60.20,AX:0.123,AY:-0.045,AZ:9.810,GX:0.12,GY:-0.23,GZ:0.05\r\n"
 */
typedef struct {
    float temp, hum;
    float ax, ay, az;
    float gx, gy, gz;
    bool  valid;
} sensor_data_t;

esp_err_t    uart_handler_init(void);

/* Non-blocking read. Returns valid=false if no complete line yet. */
sensor_data_t uart_read_sensor(void);

/* Send a raw command line to STM32 (appends '\n') */
void         uart_send_cmd(const char *cmd);

/* Convenience helpers */
void uart_cmd_led     (bool on);
void uart_cmd_sensor  (const char *name, bool on);   /* "MPU" or "AM" */
void uart_cmd_interval(uint32_t ms);
