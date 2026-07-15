#pragma once
#include "esp_err.h"
#include <stdbool.h>

/* Called when a subscribed message arrives */
typedef void (*mqtt_msg_cb_t)(const char *topic, const char *payload, int payload_len);

esp_err_t   mqtt_manager_init(mqtt_msg_cb_t cb);  /* tries primary 90s → fallback */
void        mqtt_manager_loop(void);               /* call periodically if needed */
bool        mqtt_manager_connected(void);
esp_err_t   mqtt_manager_publish(const char *topic, const char *payload, int qos, int retain);
const char *mqtt_manager_active_broker(void);
