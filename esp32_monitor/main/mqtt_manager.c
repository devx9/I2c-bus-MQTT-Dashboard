/*
 * mqtt_manager.c  |  IDF v5.1
 *
 * - Tries MQTT_URI_PRIMARY for up to MQTT_CONNECT_TIMEOUT_MS (90 s)
 * - If not connected → switches to MQTT_URI_FALLBACK (hardcoded)
 * - Subscribes to all ctrl topics after connect
 * - Publishes LWT: TOPIC_STATUS {"status":"offline"} (retain=1)
 */

#include "mqtt_manager.h"
#include "config.h"
#include "mqtt_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <string.h>

static const char *TAG = "MQTTMgr";

#define BIT_MQTT_CONNECTED  BIT0

static esp_mqtt_client_handle_t s_client       = NULL;
static mqtt_msg_cb_t            s_user_cb      = NULL;
static bool                     s_connected    = false;
static bool                     s_use_fallback = false;
static EventGroupHandle_t       s_eg;

static const char *s_active_broker = MQTT_URI_PRIMARY;

/* ── Subscribe after connect ────────────────────────────────────── */
static void subscribe_all(void)
{
    esp_mqtt_client_subscribe(s_client, TOPIC_CTRL_LED,      1);
    esp_mqtt_client_subscribe(s_client, TOPIC_CTRL_SENSOR,   1);
    esp_mqtt_client_subscribe(s_client, TOPIC_CTRL_INTERVAL, 1);
    esp_mqtt_client_subscribe(s_client, TOPIC_CTRL_RAW,      1);
    vTaskDelay(pdMS_TO_TICKS(100)); 
    ESP_LOGI(TAG, "Subscribed to all ctrl topics");
}

/* ── MQTT event handler ─────────────────────────────────────────── */
static void mqtt_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {

    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        xEventGroupSetBits(s_eg, BIT_MQTT_CONNECTED);
        ESP_LOGI(TAG, "Connected to %s", s_active_broker);

        /* Publish online status */
        esp_mqtt_client_publish(s_client, TOPIC_STATUS,
                                "{\"status\":\"online\"}", 0, 1, 1);
        subscribe_all();
        break;

    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        xEventGroupClearBits(s_eg, BIT_MQTT_CONNECTED);
        ESP_LOGW(TAG, "Disconnected – will auto-reconnect");
        break;

    case MQTT_EVENT_DATA:
        if (s_user_cb && ev->topic && ev->data) {
            /* IDF provides topic/data WITHOUT null terminator – copy them */
            char topic[128]   = {0};
            char payload[512] = {0};
            int  tlen = ev->topic_len   < 127  ? ev->topic_len   : 127;
            int  plen = ev->data_len    < 511  ? ev->data_len    : 511;
            memcpy(topic,   ev->topic, tlen);
            memcpy(payload, ev->data,  plen);
            ESP_LOGI(TAG, "← [%s] %s", topic, payload);
            s_user_cb(topic, payload, plen);
        }
        break;

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "Error: type=%d", ev->error_handle->error_type);
        break;

    default:
        break;
    }
}

/* ── Create and start client with a given URI ───────────────────── */
static esp_err_t create_client(const char *uri)
{
    const esp_mqtt_client_config_t cfg = {
        .broker = {
            .address = { .uri = uri },
        },
        .credentials = {
            .client_id = MQTT_CLIENT_ID,
        },
        .session = {
            .keepalive = MQTT_KEEPALIVE,
            .last_will = {
                .topic   = TOPIC_STATUS,
                .msg     = "{\"status\":\"offline\"}",
                .qos     = 1,
                .retain  = 1,
            },
        },
        .network = {
            .reconnect_timeout_ms = 5000,
        },
    };

    if (s_client) {
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }

    s_client = esp_mqtt_client_init(&cfg);
    if (!s_client) return ESP_FAIL;

    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);
    return esp_mqtt_client_start(s_client);
}

/* ═══════════════════════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════════════════════ */
esp_err_t mqtt_manager_init(mqtt_msg_cb_t cb)
{
    s_user_cb = cb;
    s_eg      = xEventGroupCreate();

    /* ── Try primary broker ──────────────────────────────────────── */
    s_active_broker  = MQTT_URI_PRIMARY;
    s_use_fallback   = false;
    ESP_LOGI(TAG, "Trying primary: %s  (timeout %lus)",
             MQTT_URI_PRIMARY, (unsigned long)(MQTT_CONNECT_TIMEOUT_MS / 1000));

    ESP_ERROR_CHECK(create_client(MQTT_URI_PRIMARY));

    EventBits_t b = xEventGroupWaitBits(s_eg, BIT_MQTT_CONNECTED,
                                        pdFALSE, pdFALSE,
                                        pdMS_TO_TICKS(MQTT_CONNECT_TIMEOUT_MS));
    if (b & BIT_MQTT_CONNECTED) {
        ESP_LOGI(TAG, "Primary broker OK");
        return ESP_OK;
    }

    /* ── Primary timed out → fallback ───────────────────────────── */
    ESP_LOGW(TAG, "Primary failed after %lu s – switching to fallback: %s",
             (unsigned long)(MQTT_CONNECT_TIMEOUT_MS / 1000), MQTT_URI_FALLBACK);

    s_active_broker = MQTT_URI_FALLBACK;
    s_use_fallback  = true;
    ESP_ERROR_CHECK(create_client(MQTT_URI_FALLBACK));

    b = xEventGroupWaitBits(s_eg, BIT_MQTT_CONNECTED,
                            pdFALSE, pdFALSE,
                            pdMS_TO_TICKS(20000));
    if (b & BIT_MQTT_CONNECTED) {
        ESP_LOGI(TAG, "Fallback broker OK");
        return ESP_OK;
    }

    ESP_LOGW(TAG, "Both brokers unreachable – client will retry in background");
    return ESP_ERR_TIMEOUT;
}

void mqtt_manager_loop(void) { /* PubSubClient not needed – IDF MQTT is event-driven */ }

bool mqtt_manager_connected(void) { return s_connected; }

esp_err_t mqtt_manager_publish(const char *topic, const char *payload,
                               int qos, int retain)
{
    if (!s_connected || !s_client) return ESP_ERR_INVALID_STATE;
    int id = esp_mqtt_client_publish(s_client, topic, payload, 0, qos, retain);
    if (id < 0) { ESP_LOGE(TAG, "Publish fail on %s", topic); return ESP_FAIL; }
    ESP_LOGI(TAG, "→ [%s] %s", topic, payload);
    return ESP_OK;
}

const char *mqtt_manager_active_broker(void) { return s_active_broker; }
