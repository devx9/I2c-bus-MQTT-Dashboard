#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

esp_err_t oled_init(void);
void      oled_clear(void);

/* row 0-7  (8 px each on 64-px display, text size 1 = 6×8 px, 21 chars/row)
 * invert=true → white background black text                                  */
void      oled_row(uint8_t row, const char *text, bool invert);

/* Prebuilt screens */
void      oled_boot(const char *line1, const char *line2);
void      oled_sensors(float temp, float hum,
                       float ax, float ay, float az,
                       float gx, float gy, float gz);
void      oled_status(const char *ip, bool mqtt_ok, bool stm32_ok,
                      char broker_char);
