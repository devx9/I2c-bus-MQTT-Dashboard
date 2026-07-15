#pragma once
#include "esp_err.h"
#include <stdbool.h>

/* States shown on OLED / Serial */
typedef enum {
    WIFI_MGR_IDLE,
    WIFI_MGR_PROVISIONING,  /* SoftAP + SmartConfig both active */
    WIFI_MGR_CONNECTING,
    WIFI_MGR_CONNECTED,
} wifi_mgr_state_t;

/* WiFi network info for scanning */
typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t channel;
    uint8_t authmode;
} wifi_ap_info_t;

esp_err_t      wifi_manager_init(void);   /* blocks until connected */
bool           wifi_manager_connected(void);
void           wifi_manager_get_ip(char *buf, size_t len);
wifi_mgr_state_t wifi_manager_state(void);

/* New functions for boot button handling and network scanning */
bool           wifi_manager_check_boot_button(void);
esp_err_t      wifi_manager_scan_networks(wifi_ap_info_t **ap_list, uint16_t *count);
void           wifi_manager_free_scan_results(wifi_ap_info_t *ap_list);
