#include "net_manager_priv.h"
#include "web_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_http_server.h"
#include "esp_log.h"
static const char *TAG = "web_config";
#define POST_MAX_BODY_LEN       1024U
#define WIFI_OFF_RESPONSE_DELAY 180U
extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");
extern const uint8_t style_css_start[]  asm("_binary_style_css_start");
extern const uint8_t style_css_end[]    asm("_binary_style_css_end");
extern const uint8_t app_js_start[]     asm("_binary_app_js_start");
extern const uint8_t app_js_end[]       asm("_binary_app_js_end");
static httpd_handle_t s_httpd = NULL;
static size_t bounded_strlen(const char *s, size_t max_len)
{
    size_t i = 0;
    while (i < max_len && s[i] != '\0') {
        i++;
    }
    return i;
}
static void set_err(char *err_msg, size_t err_len, const char *msg)
{
    if (err_msg != NULL && err_len > 0U) {
        strncpy(err_msg, msg, err_len - 1U);
        err_msg[err_len - 1U] = '\0';
    }
}
esp_err_t web_config_validate(const sys_config_t *cfg, char *err_msg, size_t err_len)
{
    if (cfg == NULL) {
        set_err(err_msg, err_len, "Config pointer is NULL");
        return ESP_ERR_INVALID_ARG;
    }
    if (bounded_strlen(cfg->wifi_ssid, sizeof(cfg->wifi_ssid)) >= sizeof(cfg->wifi_ssid)) {
        set_err(err_msg, err_len, "wifi_ssid exceeds 31 chars");
        return ESP_ERR_INVALID_ARG;
    }
    size_t pass_len = bounded_strlen(cfg->wifi_pass, sizeof(cfg->wifi_pass));
    if (pass_len >= sizeof(cfg->wifi_pass) || (pass_len > 0U && pass_len < 8U)) {
        set_err(err_msg, err_len, "wifi_pass must be empty or 8~63 chars");
        return ESP_ERR_INVALID_ARG;
    }
    size_t url_len = bounded_strlen(cfg->server_url, sizeof(cfg->server_url));
    if (url_len >= sizeof(cfg->server_url)) {
        set_err(err_msg, err_len, "server_url exceeds 127 chars");
        return ESP_ERR_INVALID_ARG;
    }
    if (url_len > 0U) {
        bool valid_scheme = (strncmp(cfg->server_url, "http://", 7) == 0) ||
                            (strncmp(cfg->server_url, "https://", 8) == 0) ||
                            (strncmp(cfg->server_url, "ws://", 5) == 0) ||
                            (strncmp(cfg->server_url, "wss://", 6) == 0);
        if (!valid_scheme) {
            set_err(err_msg, err_len, "server_url must start with http/https/ws/wss");
            return ESP_ERR_INVALID_ARG;
        }
    }
    if (cfg->sample_interval_sec < 5U || cfg->sample_interval_sec > 3600U) {
        set_err(err_msg, err_len, "sample_interval_sec must be 5~3600");
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->psram_window_hours < 1U || cfg->psram_window_hours > 24U) {
        set_err(err_msg, err_len, "psram_window_hours must be 1~24");
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->eeprom_warn_pct < 50U || cfg->eeprom_warn_pct > 95U) {
        set_err(err_msg, err_len, "eeprom_warn_pct must be 50~95");
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->sd_warn_free_mb < SYS_CONFIG_SD_WARN_FREE_MB_MIN ||
        cfg->sd_warn_free_mb > SYS_CONFIG_SD_WARN_FREE_MB_MAX) {
        set_err(err_msg, err_len, "sd_warn_free_mb must be 50~1000");
        return ESP_ERR_INVALID_ARG;
    }
    if (bounded_strlen(cfg->cloud_token, sizeof(cfg->cloud_token)) >= sizeof(cfg->cloud_token)) {
        set_err(err_msg, err_len, "cloud_token exceeds 127 chars");
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->sgp41_voc_warn < 1U || cfg->sgp41_voc_warn > 500U ||
        cfg->sgp41_nox_warn < 1U || cfg->sgp41_nox_warn > 500U) {
        set_err(err_msg, err_len, "sgp41 warn thresholds must be 1~500");
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->sgp41_warn_cooldown_min > 1440U) {
        set_err(err_msg, err_len, "sgp41_warn_cooldown_min must be 0~1440");
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->system_volume > 100U) {
        set_err(err_msg, err_len, "system_volume must be 0~100");
        return ESP_ERR_INVALID_ARG;
    }
    set_err(err_msg, err_len, "OK");
    return ESP_OK;
}
static esp_err_t http_get_root_handler(httpd_req_t *req)
{
    return web_api_send_static(req, index_html_start, index_html_end,
                               "text/html; charset=utf-8",
                               "public, max-age=300");
}
static esp_err_t http_get_css_handler(httpd_req_t *req)
{
    return web_api_send_static(req, style_css_start, style_css_end,
                               "text/css; charset=utf-8",
                               "public, max-age=300");
}
static esp_err_t http_get_js_handler(httpd_req_t *req)
{
    return web_api_send_static(req, app_js_start, app_js_end,
                               "application/javascript; charset=utf-8",
                               "public, max-age=300");
}
static esp_err_t http_get_config_handler(httpd_req_t *req)
{
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    char esc_ssid[64], esc_url[256], json[768];
    web_api_json_escape(esc_ssid, sizeof(esc_ssid), cfg.wifi_ssid);
    web_api_json_escape(esc_url, sizeof(esc_url), cfg.server_url);
    /* Token 只回 has_token，永不回傳明文。SGP41 週期固定 1s（readonly）。 */
    snprintf(json, sizeof(json),
             "{\"wifi_ssid\":\"%s\",\"has_pass\":%s,\"server_url\":\"%s\","
             "\"has_token\":%s,\"sgp41_interval_sec\":1,"
             "\"sample_interval_sec\":%u,\"psram_window_hours\":%u,"
             "\"eeprom_warn_pct\":%u,\"sd_warn_free_mb\":%u,"
             "\"sgp41_voc_warn\":%u,\"sgp41_nox_warn\":%u,"
             "\"sgp41_warn_sound_en\":%s,\"sgp41_warn_cooldown_min\":%u,"
             "\"system_volume\":%u}",
             esc_ssid, (cfg.wifi_pass[0] != '\0') ? "true" : "false", esc_url,
             (cfg.cloud_token[0] != '\0') ? "true" : "false",
             (unsigned)cfg.sample_interval_sec, (unsigned)cfg.psram_window_hours,
             (unsigned)cfg.eeprom_warn_pct, (unsigned)cfg.sd_warn_free_mb,
             (unsigned)cfg.sgp41_voc_warn, (unsigned)cfg.sgp41_nox_warn,
             cfg.sgp41_warn_sound_en ? "true" : "false",
             (unsigned)cfg.sgp41_warn_cooldown_min, (unsigned)cfg.system_volume);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}
static esp_err_t http_post_save_handler(httpd_req_t *req)
{
    char body[POST_MAX_BODY_LEN + 1U];
    if (!web_api_recv_post_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }

    sys_config_t candidate;
    net_mgr_get_config_copy(&candidate);

    char val[128];
    if (web_api_extract_form_field(body, "wifi_ssid", val, sizeof(val))) {
        strncpy(candidate.wifi_ssid, val, sizeof(candidate.wifi_ssid) - 1U);
        candidate.wifi_ssid[sizeof(candidate.wifi_ssid) - 1U] = '\0';
    }
    if (web_api_extract_form_field(body, "wifi_pass", val, sizeof(val)) && val[0] != '\0') {
        strncpy(candidate.wifi_pass, val, sizeof(candidate.wifi_pass) - 1U);
        candidate.wifi_pass[sizeof(candidate.wifi_pass) - 1U] = '\0';
    }
    if (web_api_extract_form_field(body, "server_url", val, sizeof(val))) {
        strncpy(candidate.server_url, val, sizeof(candidate.server_url) - 1U);
        candidate.server_url[sizeof(candidate.server_url) - 1U] = '\0';
    }
    if (web_api_extract_form_field(body, "sample_interval_sec", val, sizeof(val))) {
        candidate.sample_interval_sec = (uint16_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "psram_window_hours", val, sizeof(val))) {
        candidate.psram_window_hours = (uint8_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "eeprom_warn_pct", val, sizeof(val))) {
        candidate.eeprom_warn_pct = (uint8_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "sd_warn_free_mb", val, sizeof(val))) {
        candidate.sd_warn_free_mb = (uint16_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "cloud_token", val, sizeof(val)) && val[0] != '\0') {
        strncpy(candidate.cloud_token, val, sizeof(candidate.cloud_token) - 1U);
        candidate.cloud_token[sizeof(candidate.cloud_token) - 1U] = '\0';
    }
    if (web_api_extract_form_field(body, "sgp41_voc_warn", val, sizeof(val))) {
        candidate.sgp41_voc_warn = (uint16_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "sgp41_nox_warn", val, sizeof(val))) {
        candidate.sgp41_nox_warn = (uint16_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "sgp41_warn_cooldown_min", val, sizeof(val))) {
        candidate.sgp41_warn_cooldown_min = (uint16_t)strtoul(val, NULL, 10);
    }
    if (web_api_extract_form_field(body, "sgp41_warn_sound_en", val, sizeof(val))) {
        candidate.sgp41_warn_sound_en =
            (strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0) ? 1U : 0U;
    }
    /* sgp41_interval_sec 為 readonly：忽略任何提交值，save 時 sanitize 強制 1。 */
    candidate.sgp41_interval_sec = SYS_CONFIG_DEFAULT_SGP41_SEC;
    candidate.sht41_interval_sec = candidate.sample_interval_sec;

    char err_msg[96];
    if (web_config_validate(&candidate, err_msg, sizeof(err_msg)) != ESP_OK) {
        httpd_resp_set_status(req, HTTPD_400);
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_send(req, err_msg, HTTPD_RESP_USE_STRLEN);
    }
    if (net_mgr_save_config(&candidate) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "NVS save failed");
        return ESP_FAIL;
    }

    net_mode_ctrl_on_config_saved(&candidate);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, "設定已儲存成功！<a href='/'>返回</a>", HTTPD_RESP_USE_STRLEN);
}

static esp_err_t http_post_switch_handler(httpd_req_t *req)
{
    char body[256];
    if (!web_api_recv_post_body(req, body, sizeof(body))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }

    char val[16];
    if (web_api_extract_form_field(body, "cloud_en", val, sizeof(val))) {
        bool c_en = (strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0);
        net_manager_set_cloud_enabled(c_en);
    }
    if (web_api_extract_form_field(body, "wifi_en", val, sizeof(val))) {
        bool w_en = (strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0);
        if (!w_en) {
            net_mode_ctrl_set_wifi_delayed(false, WIFI_OFF_RESPONSE_DELAY);
        } else {
            (void)net_manager_set_wifi_enabled(true);
        }
    }

    char json[128];
    snprintf(json, sizeof(json),
             "{\"ok\":true,\"wifi_en\":%s,\"cloud_en\":%s}",
             net_manager_is_wifi_enabled() ? "true" : "false",
             net_manager_is_cloud_enabled() ? "true" : "false");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

esp_err_t web_config_httpd_start(void)
{
    if (s_httpd != NULL) {
        return ESP_OK;
    }

    httpd_config_t httpd_cfg   = HTTPD_DEFAULT_CONFIG();
    httpd_cfg.core_id          = 0;
    httpd_cfg.stack_size       = 8192;
    httpd_cfg.max_open_sockets = 7;
    httpd_cfg.lru_purge_enable = true;
    httpd_cfg.max_uri_handlers = 12;

    esp_err_t err = httpd_start(&s_httpd, &httpd_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start 失敗: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",          .method = HTTP_GET,  .handler = http_get_root_handler },
        { .uri = "/style.css", .method = HTTP_GET,  .handler = http_get_css_handler },
        { .uri = "/app.js",    .method = HTTP_GET,  .handler = http_get_js_handler },
        { .uri = "/config",    .method = HTTP_GET,  .handler = http_get_config_handler },
        { .uri = "/save",      .method = HTTP_POST, .handler = http_post_save_handler },
        { .uri = "/switch",    .method = HTTP_POST, .handler = http_post_switch_handler },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        (void)httpd_register_uri_handler(s_httpd, &uris[i]);
    }
    (void)web_api_register_routes(s_httpd);
    return ESP_OK;
}

esp_err_t web_config_start(const sys_config_t *cfg)
{
    (void)cfg;
    return web_config_httpd_start();
}

void web_config_stop(void)
{
    if (s_httpd != NULL) {
        (void)httpd_stop(s_httpd);
        s_httpd = NULL;
    }
}