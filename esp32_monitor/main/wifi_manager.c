/*
 * wifi_manager.c  |  IDF v5.1
 *
 * Fixes applied vs previous version:
 *  1. DNS server task  →  redirects ALL domains to 192.168.4.1
 *     (Android & iOS captive portal detection now works)
 *  2. Extra HTTP handlers for captive portal detection URLs
 *     (Android: /generate_204, /gen_204, /connectivitycheck
 *      Apple:   /hotspot-detect.html, /library/test/success.html
 *      Windows: /ncsi.txt, /redirect)
 *  3. AP authmode changed to WIFI_AUTH_WPA_WPA2_PSK
 *     (fixes CCMP replay detected error with some phones)
 *
 * USE_SMARTCONFIG = 0  →  SoftAP  (web page at 192.168.4.1)
 * USE_SMARTCONFIG = 1  →  SmartConfig (ESP-Touch app)
 */

#include "wifi_manager.h"
#include "config.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "driver/gpio.h"
#include <string.h>
#include <stdlib.h>

#if (USE_SMARTCONFIG == 1)
#  include "esp_smartconfig.h"
#endif

#if (USE_SMARTCONFIG == 0)
#  include "esp_http_server.h"
#endif

static const char *TAG = "WiFiMgr";

#define BIT_CONNECTED    BIT0
#define BIT_CREDS_READY  BIT1

static EventGroupHandle_t  s_eg;
static wifi_mgr_state_t    s_state     = WIFI_MGR_IDLE;
static bool                s_connected = false;
static char                s_ssid[64]  = {0};
static char                s_pass[64]  = {0};
static esp_netif_t        *s_sta_if    = NULL;
static esp_netif_t        *s_ap_if     = NULL;

/* ─── DNS server task handle (so we can delete it later) ─────────── */
static TaskHandle_t        s_dns_task  = NULL;

/* ═══════════════════════════════════════════════════════════════════
 *  NVS helpers
 * ═══════════════════════════════════════════════════════════════════ */
static bool nvs_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = sizeof(s_ssid); nvs_get_str(h, "ssid", s_ssid, &n);
    n = sizeof(s_pass);        nvs_get_str(h, "pass", s_pass, &n);
    nvs_close(h);
    return strlen(s_ssid) > 0;
}

static void nvs_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "ssid", ssid);
    nvs_set_str(h, "pass",  pass);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Credentials saved to NVS");
}

static void nvs_clear(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_erase_all(h); nvs_commit(h); nvs_close(h);
}

/* ═══════════════════════════════════════════════════════════════════
 *  Minimal DNS server
 *  Responds to EVERY DNS query with 192.168.4.1
 *  This is the key piece that triggers the OS captive portal popup.
 * ═══════════════════════════════════════════════════════════════════ */
#define DNS_PORT  53
#define DNS_MAX_LEN 512

/* Build a DNS response that points everything to 192.168.4.1 */
static int dns_build_reply(const uint8_t *query, int qlen, uint8_t *reply, int rmax)
{
    if (qlen < 12 || rmax < qlen + 16) return -1;

    memcpy(reply, query, qlen);

    /* Flags: response, authoritative, no error */
    reply[2] = 0x81;
    reply[3] = 0x80;
    /* 1 answer */
    reply[6] = 0x00;
    reply[7] = 0x01;

    int pos = qlen;
    /* Answer: pointer back to question name (0xC00C) */
    reply[pos++] = 0xC0;
    reply[pos++] = 0x0C;
    /* Type A */
    reply[pos++] = 0x00; reply[pos++] = 0x01;
    /* Class IN */
    reply[pos++] = 0x00; reply[pos++] = 0x01;
    /* TTL = 60 s */
    reply[pos++] = 0x00; reply[pos++] = 0x00;
    reply[pos++] = 0x00; reply[pos++] = 0x3C;
    /* RDLENGTH = 4 */
    reply[pos++] = 0x00; reply[pos++] = 0x04;
    /* RDATA = 192.168.4.1 */
    reply[pos++] = 192;
    reply[pos++] = 168;
    reply[pos++] = 4;
    reply[pos++] = 1;

    return pos;
}

static void dns_server_task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "DNS socket create failed");
        vTaskDelete(NULL); return;
    }

    /* Allow reuse so restart doesn't block */
    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    /* Bind to all interfaces on port 53 */
    struct sockaddr_in addr = {
        .sin_family      = AF_INET,
        .sin_port        = htons(DNS_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "DNS bind failed – port 53 may need root on host");
        close(sock);
        vTaskDelete(NULL); return;
    }

    ESP_LOGI(TAG, "DNS server running on port 53 (redirects all → 192.168.4.1)");

    uint8_t buf[DNS_MAX_LEN];
    uint8_t reply[DNS_MAX_LEN + 32];

    while (1) {
        struct sockaddr_in client;
        socklen_t clen = sizeof(client);
        int n = recvfrom(sock, buf, sizeof(buf), 0,
                         (struct sockaddr *)&client, &clen);
        if (n <= 0) continue;

        int rlen = dns_build_reply(buf, n, reply, sizeof(reply));
        if (rlen > 0) {
            sendto(sock, reply, rlen, 0,
                   (struct sockaddr *)&client, clen);
        }
    }
    close(sock);
    vTaskDelete(NULL);
}

/* ═══════════════════════════════════════════════════════════════════
 *  Onboard LED task  –  WiFi status indicator (GPIO2)
 *  Blinking  → SoftAP / SmartConfig provisioning
 *  Solid ON  → WiFi connected
 *  OFF       → No WiFi
 * ═══════════════════════════════════════════════════════════════════ */
static void led_status_task(void *arg)
{
    gpio_config_t led_conf = {
        .pin_bit_mask  = (1ULL << WIFI_LED_GPIO),
        .mode          = GPIO_MODE_OUTPUT,
        .pull_up_en    = GPIO_PULLUP_DISABLE,
        .pull_down_en  = GPIO_PULLDOWN_DISABLE,
        .intr_type     = GPIO_INTR_DISABLE,
    };
    gpio_config(&led_conf);
    gpio_set_level(WIFI_LED_GPIO, 0);

    while (1) {
        if (s_connected) {
            gpio_set_level(WIFI_LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(200));
        } else if (s_state == WIFI_MGR_PROVISIONING) {
            gpio_set_level(WIFI_LED_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(WIFI_LED_BLINK_MS));
            gpio_set_level(WIFI_LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(WIFI_LED_BLINK_MS));
        } else {
            gpio_set_level(WIFI_LED_GPIO, 0);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 *  WiFi / IP event handler
 * ═══════════════════════════════════════════════════════════════════ */
static void event_handler(void *arg, esp_event_base_t base,
                           int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_connected = false;
            if (s_state == WIFI_MGR_CONNECTED) {
                ESP_LOGW(TAG, "Disconnected – reconnecting");
                esp_wifi_connect();
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_connected = true;
        s_state     = WIFI_MGR_CONNECTED;
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_eg, BIT_CONNECTED);

#if (USE_SMARTCONFIG == 1)
    } else if (base == SC_EVENT) {
        if (id == SC_EVENT_GOT_SSID_PSWD) {
            smartconfig_event_got_ssid_pswd_t *e = data;
            strlcpy(s_ssid, (char *)e->ssid,    sizeof(s_ssid));
            strlcpy(s_pass, (char *)e->password, sizeof(s_pass));
            ESP_LOGI(TAG, "SmartConfig: SSID=%s", s_ssid);
            nvs_save(s_ssid, s_pass);
            xEventGroupSetBits(s_eg, BIT_CREDS_READY);
        } else if (id == SC_EVENT_SEND_ACK_DONE) {
            esp_smartconfig_stop();
        }
#endif
    }
}

/* ═══════════════════════════════════════════════════════════════════
 *  SoftAP  HTTP server  (USE_SMARTCONFIG = 0)
 * ═══════════════════════════════════════════════════════════════════ */
#if (USE_SMARTCONFIG == 0)

/* ── HTML pages ──────────────────────────────────────────────────── */
static const char PROV_HTML[] =
    "<!DOCTYPE html><html><head>"
    "<meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>IoT Monitor Setup</title>"
    "<style>"
    "*{box-sizing:border-box;margin:0;padding:0}"
    "body{min-height:100vh;display:flex;align-items:center;"
    "justify-content:center;background:#0d1b2a;font-family:Arial}"
    ".c{background:#1b2838;color:#cdd6f4;border-radius:14px;"
    "padding:36px 28px;width:360px;box-shadow:0 8px 32px rgba(0,0,0,.5)}"
    "h2{text-align:center;color:#89b4fa;margin-bottom:8px}"
    ".sub{text-align:center;font-size:.8rem;color:#6c7086;margin-bottom:22px}"
    "label{display:block;font-size:.85rem;color:#a6adc8;"
    "margin-top:14px;margin-bottom:4px}"
    "input{width:100%;padding:10px 12px;border-radius:8px;"
    "border:1px solid #45475a;background:#313244;"
    "color:#cdd6f4;font-size:1rem}"
    "button{width:100%;padding:12px;margin-top:20px;border:none;"
    "border-radius:8px;background:#89b4fa;color:#1e1e2e;"
    "font-size:1rem;font-weight:700;cursor:pointer}"
    ".networks{margin-top:20px;max-height:200px;overflow-y:auto}"
    ".net{padding:10px;background:#313244;border-radius:6px;"
    "margin-bottom:6px;cursor:pointer;border-left:3px solid #89b4fa;"
    "transition:.2s}"
    ".net:hover{background:#45475a}"
    ".net-name{font-weight:700;color:#cdd6f4}"
    ".net-signal{font-size:.75rem;color:#a6adc8}"
    ".scan-btn{background:#a6e3a1;color:#0d1b2a;margin-top:10px}"
    ".loading{text-align:center;color:#6c7086;padding:10px}"
    "</style></head>"
    "<body><div class='c'>"
    "<h2>&#128267; IoT Monitor</h2>"
    "<p class='sub'>Dev Patel &bull; 23EC074</p>"
    "<button class='scan-btn' onclick='scanNetworks()'>Scan Networks</button>"
    "<div class='networks' id='networks'>"
    "<div class='loading' id='loading' style='display:none'>Scanning...</div>"
    "</div>"
    "<form action='/save' method='POST'>"
    "<label>WiFi Network (SSID)</label>"
    "<input id='ssid' name='ssid' type='text' placeholder='Your router name'"
    " required autocomplete='off'>"
    "<label>Password</label>"
    "<input id='pass' name='pass' type='password'"
    " placeholder='Leave blank if open network'>"
    "<button type='submit'>Connect &#8594;</button>"
    "</form>"
    "<script>"
    "function scanNetworks(){var l=document.getElementById('loading'),n=document.getElementById('networks');"
    "l.style.display='block';n.innerHTML='';"
    "fetch('/scan').then(r=>r.json()).then(d=>{l.style.display='none';"
    "if(d.networks && d.networks.length>0){"
    "d.networks.forEach(x=>{var el=document.createElement('div');el.className='net';"
    "var rssi=x.rssi>-50?'Strong':x.rssi>-70?'Good':'Weak';"
    "el.innerHTML='<div class=\"net-name\">'+x.ssid+'</div><div class=\"net-signal\">'+rssi+' ('+x.rssi+'dBm)</div>';"
    "el.onclick=()=>{document.getElementById('ssid').value=x.ssid};"
    "n.appendChild(el)})}"
    "else n.innerHTML='<div class=\"loading\">No networks found</div>';"
    "}).catch(e=>{l.style.display='none';n.innerHTML='<div class=\"loading\">Scan failed</div>'})}"
    "</script></div></body></html>";

static const char OK_HTML[] =
    "<!DOCTYPE html><html><head><meta charset='utf-8'><title>Saved</title>"
    "<style>body{background:#0d1b2a;color:#a6e3a1;font-family:Arial;"
    "display:flex;justify-content:center;align-items:center;height:100vh}"
    ".c{text-align:center;background:#1b2838;border-radius:14px;padding:40px}"
    "h2{font-size:2rem;margin-bottom:10px}p{color:#cdd6f4}</style>"
    "</head><body><div class='c'>"
    "<h2>&#10003; Saved!</h2><p>Connecting to your WiFi&hellip;</p>"
    "<p style='color:#6c7086;font-size:.8rem;margin-top:12px'>"
    "You can close this page.</p>"
    "</div></body></html>";

/* Captive portal stub page – redirects to the config form */
static const char REDIRECT_HTML[] =
    "<!DOCTYPE html><html><head>"
    "<meta http-equiv='refresh' content='0;url=http://192.168.4.1/'>"
    "</head><body>"
    "<a href='http://192.168.4.1/'>Open setup page</a>"
    "</body></html>";

/* ── URL decode helper ───────────────────────────────────────────── */
static void url_decode(char *dst, const char *src, size_t dstlen)
{
    size_t i = 0;
    while (*src && i < dstlen - 1) {
        if (src[0]=='%' && src[1] && src[2]) {
            char h[3]={src[1],src[2],0};
            dst[i++]=(char)strtol(h,NULL,16); src+=3;
        } else { dst[i++]=(*src=='+')?32:*src; src++; }
    }
    dst[i]='\0';
}

static void get_field(const char *body, const char *key,
                      char *out, size_t outlen)
{
    char needle[32];
    snprintf(needle, sizeof(needle), "%s=", key);
    const char *p = strstr(body, needle);
    if (!p) { out[0]='\0'; return; }
    p += strlen(needle);
    const char *end = strchr(p, '&');
    char tmp[128]={0};
    if (end) {
        size_t n=(size_t)(end-p);
        if(n>=sizeof(tmp)) n=sizeof(tmp)-1;
        memcpy(tmp,p,n);
    } else strlcpy(tmp,p,sizeof(tmp));
    url_decode(out,tmp,outlen);
}

/* ── HTTP handlers ───────────────────────────────────────────────── */
static esp_err_t handle_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, PROV_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_save(httpd_req_t *req)
{
    char body[256]={0};
    int r = httpd_req_recv(req, body, sizeof(body)-1);
    if (r<=0) return httpd_resp_send_500(req);
    body[r]='\0';

    char ssid[64]={0}, pass[64]={0};
    get_field(body,"ssid",ssid,sizeof(ssid));
    get_field(body,"pass",pass,sizeof(pass));
    if (!strlen(ssid))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID empty");

    httpd_resp_set_type(req,"text/html");
    httpd_resp_send(req, OK_HTML, HTTPD_RESP_USE_STRLEN);

    strlcpy(s_ssid, ssid, sizeof(s_ssid));
    strlcpy(s_pass, pass, sizeof(s_pass));
    nvs_save(s_ssid, s_pass);
    ESP_LOGI(TAG, "SoftAP got creds: SSID=%s", s_ssid);

    vTaskDelay(pdMS_TO_TICKS(600));
    xEventGroupSetBits(s_eg, BIT_CREDS_READY);
    return ESP_OK;
}

/*
 * Captive portal detection handler
 * Android hits /generate_204 and expects HTTP 204 when online.
 * We return 200 + redirect HTML so Android shows the "Sign in" popup.
 */
static esp_err_t handle_captive(httpd_req_t *req)
{
    /* Send Location header to redirect browser to our setup page */
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, REDIRECT_HTML, HTTPD_RESP_USE_STRLEN);
}

/* Android needs a 200 + "<!DOCTYPE" for some detection paths */
static esp_err_t handle_android_204(httpd_req_t *req)
{
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, REDIRECT_HTML, HTTPD_RESP_USE_STRLEN);
}

/* Apple: /hotspot-detect.html expects "<SUCCESS>" in body */
static esp_err_t handle_apple(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    /* Return our page; Apple shows captive portal for any non-"<SUCCESS>" */
    return httpd_resp_send(req, PROV_HTML, HTTPD_RESP_USE_STRLEN);
}

/* Windows NCSI: /ncsi.txt expects "Microsoft NCSI" */
static esp_err_t handle_ncsi(httpd_req_t *req)
{
    /* Don't return the expected string → Windows shows captive portal */
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, "IoT Monitor", HTTPD_RESP_USE_STRLEN);
}

/* Catch-all: anything else → redirect to setup page */
static esp_err_t handle_any(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

/* ── WiFi Network Scan Handler ────────────────────────────────────── */
static esp_err_t handle_scan(httpd_req_t *req)
{
    wifi_ap_info_t *ap_list = NULL;
    uint16_t ap_count = 0;
    
    /* Perform WiFi scan */
    esp_err_t ret = wifi_manager_scan_networks(&ap_list, &ap_count);
    
    if (ret != ESP_OK) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, "{\"networks\":[]}", HTTPD_RESP_USE_STRLEN);
    }
    
    /* Build JSON response */
    char *json_buf = malloc(8192);
    if (!json_buf) {
        wifi_manager_free_scan_results(ap_list);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    int pos = snprintf(json_buf, 8192, "{\"networks\":[");
    
    for (uint16_t i = 0; i < ap_count && pos < 8000; i++) {
        if (i > 0) pos += snprintf(json_buf + pos, 8192 - pos, ",");
        
        pos += snprintf(json_buf + pos, 8192 - pos,
                        "{\"ssid\":\"%s\",\"rssi\":%d,\"channel\":%d}",
                        ap_list[i].ssid, ap_list[i].rssi, ap_list[i].channel);
    }
    
    pos += snprintf(json_buf + pos, 8192 - pos, "]}");
    
    httpd_resp_set_type(req, "application/json");
    esp_err_t send_ret = httpd_resp_send(req, json_buf, HTTPD_RESP_USE_STRLEN);
    
    free(json_buf);
    wifi_manager_free_scan_results(ap_list);
    
    return send_ret;
}

/* ── Start HTTP server ───────────────────────────────────────────── */
static httpd_handle_t start_httpd(void)
{
    httpd_config_t cfg   = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn     = httpd_uri_match_wildcard;  /* enable wildcard */

    httpd_handle_t srv = NULL;
    if (httpd_start(&srv, &cfg) != ESP_OK) return NULL;

    /* Main config page */
    const httpd_uri_t r_root  = {.uri="/",     .method=HTTP_GET,  .handler=handle_root };
    const httpd_uri_t r_save  = {.uri="/save",  .method=HTTP_POST, .handler=handle_save };
    
    /* WiFi scan endpoint */
    const httpd_uri_t r_scan  = {.uri="/scan",  .method=HTTP_GET,  .handler=handle_scan };

    /* Android captive portal detection */
    const httpd_uri_t r_g204  = {.uri="/generate_204",          .method=HTTP_GET, .handler=handle_android_204};
    const httpd_uri_t r_gen   = {.uri="/gen_204",                .method=HTTP_GET, .handler=handle_android_204};
    const httpd_uri_t r_conn  = {.uri="/connectivitycheck",      .method=HTTP_GET, .handler=handle_captive};
    const httpd_uri_t r_conn2 = {.uri="/connectivity-check",     .method=HTTP_GET, .handler=handle_captive};

    /* Apple captive portal detection */
    const httpd_uri_t r_ap1   = {.uri="/hotspot-detect.html",           .method=HTTP_GET, .handler=handle_apple};
    const httpd_uri_t r_ap2   = {.uri="/library/test/success.html",      .method=HTTP_GET, .handler=handle_apple};
    const httpd_uri_t r_ap3   = {.uri="/bag",                            .method=HTTP_GET, .handler=handle_captive};

    /* Windows NCSI */
    const httpd_uri_t r_ncsi  = {.uri="/ncsi.txt",   .method=HTTP_GET, .handler=handle_ncsi};
    const httpd_uri_t r_redir = {.uri="/redirect",    .method=HTTP_GET, .handler=handle_captive};

    /* Wildcard catch-all – must be last */
    const httpd_uri_t r_any   = {.uri="/*",            .method=HTTP_GET, .handler=handle_any};

    httpd_register_uri_handler(srv, &r_root);
    httpd_register_uri_handler(srv, &r_save);
    httpd_register_uri_handler(srv, &r_scan);
    httpd_register_uri_handler(srv, &r_g204);
    httpd_register_uri_handler(srv, &r_gen);
    httpd_register_uri_handler(srv, &r_conn);
    httpd_register_uri_handler(srv, &r_conn2);
    httpd_register_uri_handler(srv, &r_ap1);
    httpd_register_uri_handler(srv, &r_ap2);
    httpd_register_uri_handler(srv, &r_ap3);
    httpd_register_uri_handler(srv, &r_ncsi);
    httpd_register_uri_handler(srv, &r_redir);
    httpd_register_uri_handler(srv, &r_any);

    ESP_LOGI(TAG, "HTTP server: http://192.168.4.1 (captive portal active)");
    return srv;
}

/* ── SoftAP provisioning ─────────────────────────────────────────── */
static void run_softap_provisioning(void)
{
    wifi_config_t ap_cfg = {0};
    strlcpy((char *)ap_cfg.ap.ssid,     SOFTAP_SSID, sizeof(ap_cfg.ap.ssid));
    strlcpy((char *)ap_cfg.ap.password, SOFTAP_PASS, sizeof(ap_cfg.ap.password));
    ap_cfg.ap.ssid_len       = strlen(SOFTAP_SSID);
    ap_cfg.ap.channel        = SOFTAP_CHANNEL;
    ap_cfg.ap.max_connection = SOFTAP_MAX_CONN;
    /*
     * WPA_WPA2_PSK fixes "CCMP replay detected" errors seen with
     * Android phones that use MAC address randomization.
     */
    ap_cfg.ap.authmode       = WIFI_AUTH_WPA_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "SoftAP '%s' started → http://192.168.4.1", SOFTAP_SSID);

    /* Start DNS server BEFORE HTTP so phone gets redirect on first DNS query */
    xTaskCreate(dns_server_task, "dns_srv", 4096, NULL, 5, &s_dns_task);

    /* Start HTTP server */
    httpd_handle_t httpd = start_httpd();

    /* Block until web form is submitted */
    xEventGroupWaitBits(s_eg, BIT_CREDS_READY, pdFALSE, pdFALSE,
                        pdMS_TO_TICKS(WIFI_PROV_TIMEOUT));

    /* Clean up */
    if (httpd)      httpd_stop(httpd);
    if (s_dns_task) { vTaskDelete(s_dns_task); s_dns_task = NULL; }
    
    /* Check if credentials were received */
    EventBits_t b = xEventGroupGetBits(s_eg);
    if (!(b & BIT_CREDS_READY)) {
        /* 90 seconds timeout → use fallback hardcoded credentials */
        ESP_LOGW(TAG, "Provisioning timeout! Using fallback credentials...");
        strlcpy(s_ssid, FALLBACK_SSID, sizeof(s_ssid));
        strlcpy(s_pass, FALLBACK_PASS, sizeof(s_pass));
        nvs_save(s_ssid, s_pass);
        ESP_LOGW(TAG, "Fallback: SSID=%s", s_ssid);
        xEventGroupSetBits(s_eg, BIT_CREDS_READY);
    }
}

#endif  /* USE_SMARTCONFIG == 0 */

/* ═══════════════════════════════════════════════════════════════════
 *  SmartConfig  (USE_SMARTCONFIG = 1)
 * ═══════════════════════════════════════════════════════════════════ */
#if (USE_SMARTCONFIG == 1)

static void run_smartconfig_provisioning(void)
{
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_ERROR_CHECK(esp_smartconfig_set_type(SC_TYPE_ESPTOUCH));
    smartconfig_start_config_t sc_cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_smartconfig_start(&sc_cfg));
    ESP_LOGI(TAG, "SmartConfig started – open ESP-Touch app now");

    xEventGroupWaitBits(s_eg, BIT_CREDS_READY, pdFALSE, pdFALSE,
                        pdMS_TO_TICKS(WIFI_PROV_TIMEOUT));
    esp_smartconfig_stop();
    
    /* Check if credentials were received */
    EventBits_t b = xEventGroupGetBits(s_eg);
    if (!(b & BIT_CREDS_READY)) {
        /* 90 seconds timeout → use fallback hardcoded credentials */
        ESP_LOGW(TAG, "SmartConfig timeout! Using fallback credentials...");
        strlcpy(s_ssid, FALLBACK_SSID, sizeof(s_ssid));
        strlcpy(s_pass, FALLBACK_PASS, sizeof(s_pass));
        nvs_save(s_ssid, s_pass);
        ESP_LOGW(TAG, "Fallback: SSID=%s", s_ssid);
        xEventGroupSetBits(s_eg, BIT_CREDS_READY);
    }
}

#endif  /* USE_SMARTCONFIG == 1 */

/* ═══════════════════════════════════════════════════════════════════
 *  STA connect helper
 * ═══════════════════════════════════════════════════════════════════ */
static void do_sta_connect(const char *ssid, const char *pass)
{
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid,     ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, pass, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    esp_wifi_connect();
    ESP_LOGI(TAG, "Connecting to: %s", ssid);
}

/* ═══════════════════════════════════════════════════════════════════
 *  Public API
 * ═══════════════════════════════════════════════════════════════════ */
esp_err_t wifi_manager_init(void)
{
    s_eg = xEventGroupCreate();

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_sta_if = esp_netif_create_default_wifi_sta();
    s_ap_if  = esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    /* Initialize GPIO0 (boot button) as input */
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << BOOT_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);

    /* Start LED status task (GPIO2 = onboard LED) */
    xTaskCreate(led_status_task, "led_status", 2048, NULL, 3, NULL);

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               event_handler, NULL));
#if (USE_SMARTCONFIG == 1)
    ESP_ERROR_CHECK(esp_event_handler_register(SC_EVENT, ESP_EVENT_ANY_ID,
                                               event_handler, NULL));
#endif

    /* ── Boot Button Check (must be FIRST, before NVS) ────────── */
    ESP_LOGI(TAG, "Checking boot button...");
    bool force_provisioning = wifi_manager_check_boot_button();
    
    /* ── Phase 1: try NVS credentials (SKIP if boot button pressed) */
    if (!force_provisioning && nvs_load()) {
        ESP_LOGI(TAG, "Trying stored SSID: %s", s_ssid);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
        do_sta_connect(s_ssid, s_pass);

        EventBits_t b = xEventGroupWaitBits(s_eg, BIT_CONNECTED,
                                            pdFALSE, pdFALSE,
                                            pdMS_TO_TICKS(WIFI_STA_CONNECT_TIMEOUT));
        if (b & BIT_CONNECTED) {
            ESP_LOGI(TAG, "Connected from NVS");
            return ESP_OK;
        }
        ESP_LOGW(TAG, "Stored creds failed → provisioning");
        esp_wifi_stop();
        vTaskDelay(pdMS_TO_TICKS(300));
    } else {
        if (force_provisioning) {
            ESP_LOGW(TAG, "Boot button pressed → FORCE provisioning");
        } else {
            ESP_LOGI(TAG, "No stored creds → provisioning");
        }
    }

    /* ── Phase 2: provisioning ─────────────────────────────────── */
    s_state = WIFI_MGR_PROVISIONING;

#if (USE_SMARTCONFIG == 0)
    ESP_LOGI(TAG, "Mode: SoftAP provisioning");
    run_softap_provisioning();
#elif (USE_SMARTCONFIG == 1)
    ESP_LOGI(TAG, "Mode: SmartConfig provisioning");
    run_smartconfig_provisioning();
#endif

    EventBits_t b = xEventGroupGetBits(s_eg);
    if (!(b & BIT_CREDS_READY)) {
        ESP_LOGE(TAG, "Provisioning timeout! Restarting...");
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }

    /* ── Phase 3: connect with new credentials ─────────────────── */
    s_state = WIFI_MGR_CONNECTING;
    esp_wifi_stop();
    vTaskDelay(pdMS_TO_TICKS(300));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    do_sta_connect(s_ssid, s_pass);

    EventBits_t b2 = xEventGroupWaitBits(s_eg, BIT_CONNECTED,
                                          pdFALSE, pdFALSE,
                                          pdMS_TO_TICKS(WIFI_STA_CONNECT_TIMEOUT));
    if (!(b2 & BIT_CONNECTED)) {
        ESP_LOGE(TAG, "Connect failed! Clearing NVS and restarting...");
        nvs_clear();
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }

    return ESP_OK;
}

bool wifi_manager_connected(void) { return s_connected; }

void wifi_manager_get_ip(char *buf, size_t len)
{
    if (!s_sta_if) { snprintf(buf, len, "0.0.0.0"); return; }
    esp_netif_ip_info_t info = {0};
    esp_netif_get_ip_info(s_sta_if, &info);
    snprintf(buf, len, IPSTR, IP2STR(&info.ip));
}

wifi_mgr_state_t wifi_manager_state(void) { return s_state; }

/* ═══════════════════════════════════════════════════════════════════
 *  Boot Button Handler - Check if boot button held for 2 seconds
 *  within 10 second window after boot
 * ═══════════════════════════════════════════════════════════════════ */
bool wifi_manager_check_boot_button(void)
{
    ESP_LOGI(TAG, "[BOOT] Checking boot button for %.1f sec...", 
             (float)BOOT_MODE_WINDOW_MS / 1000.0);
    
    #define SAMPLE_MS      20
    #define DEBOUNCE_MS    50
    #define WINDOW_MS      BOOT_MODE_WINDOW_MS
    #define HOLD_MS        BOOT_BUTTON_HOLD_TIME_MS
    
    uint32_t elapsed = 0;
    uint32_t press_duration = 0;
    bool was_pressed = false;
    
    while (elapsed < WINDOW_MS) {
        int lvl = gpio_get_level(BOOT_BUTTON_GPIO);
        
        if (lvl == 0) {  /* Button pressed (active low) */
            press_duration += SAMPLE_MS;
            if (!was_pressed && press_duration >= DEBOUNCE_MS) {
                was_pressed = true;
                ESP_LOGI(TAG, "[BOOT] Button PRESSED");
            }
        } else {  /* Button released */
            if (was_pressed && press_duration >= HOLD_MS) {
                ESP_LOGW(TAG, "[BOOT] Button held for %lu ms → Config mode!", 
                         (unsigned long)press_duration);
                return true;  /* Force provisioning */
            }
            press_duration = 0;
            was_pressed = false;
        }
        
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_MS));
        elapsed += SAMPLE_MS;
    }
    
    ESP_LOGI(TAG, "[BOOT] Window closed. Max press: %lu ms. Using stored creds.", 
             (unsigned long)press_duration);
    return false;  /* Use stored credentials */
}

/* ═══════════════════════════════════════════════════════════════════
 *  WiFi Network Scanning - Scan for nearby networks
 * ═══════════════════════════════════════════════════════════════════ */
esp_err_t wifi_manager_scan_networks(wifi_ap_info_t **ap_list, uint16_t *count)
{
    if (!ap_list || !count) {
        return ESP_ERR_INVALID_ARG;
    }
    
    /* Start WiFi scan */
    wifi_scan_config_t config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time = { .active = { .min = 100, .max = 300 } }
    };
    
    esp_err_t ret = esp_wifi_scan_start(&config, true);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "WiFi scan failed: %s", esp_err_to_name(ret));
        *ap_list = NULL;
        *count = 0;
        return ret;
    }
    
    /* Get scan results */
    uint16_t ap_count = 0;
    ret = esp_wifi_scan_get_ap_num(&ap_count);
    if (ret != ESP_OK || ap_count == 0) {
        ESP_LOGW(TAG, "No networks found");
        *ap_list = NULL;
        *count = 0;
        return ESP_OK;
    }
    
    /* Allocate memory for results */
    wifi_ap_record_t *ap_records = malloc(sizeof(wifi_ap_record_t) * ap_count);
    *ap_list = malloc(sizeof(wifi_ap_info_t) * ap_count);
    
    if (!ap_records || !*ap_list) {
        free(ap_records);
        free(*ap_list);
        *ap_list = NULL;
        *count = 0;
        return ESP_ERR_NO_MEM;
    }
    
    ret = esp_wifi_scan_get_ap_records(&ap_count, ap_records);
    if (ret != ESP_OK) {
        free(ap_records);
        free(*ap_list);
        *ap_list = NULL;
        *count = 0;
        return ret;
    }
    
    /* Convert to our format */
    for (uint16_t i = 0; i < ap_count; i++) {
        strlcpy((*ap_list)[i].ssid, (const char *)ap_records[i].ssid, 
                sizeof((*ap_list)[i].ssid));
        (*ap_list)[i].rssi = ap_records[i].rssi;
        (*ap_list)[i].channel = ap_records[i].primary;
        (*ap_list)[i].authmode = ap_records[i].authmode;
    }
    
    free(ap_records);
    *count = ap_count;
    
    ESP_LOGI(TAG, "[SCAN] Found %d networks", ap_count);
    return ESP_OK;
}

void wifi_manager_free_scan_results(wifi_ap_info_t *ap_list)
{
    if (ap_list) {
        free(ap_list);
    }
}