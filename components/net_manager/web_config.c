/**
 * @file web_config.c
 * @brief T-05-03: Web config HTTP handlers. All field parsing and
 *        validation live in web_form.c / web_validate.c (pure, host-
 *        tested); this file only moves bytes. Save flow: parse onto a
 *        candidate copy -> validate -> net_mgr_save_config (sanitize
 *        forces SGP41=1 s, recomputes CRC32, writes NVS) -> reply ->
 *        net_mode_ctrl_on_config_saved (apply + close AP, T-05-02).
 *        Any failure keeps the AP open and the old config untouched.
 *        Password/Token plaintext is never sent or logged.
 */
#include "net_manager_priv.h"
#include "web_api.h"
#include "web_config_core.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_http_server.h"
#include "esp_log.h"

static const char *TAG = "web_config";
/* Full form: SSID+pass+URL+Token+NTP+numbers, percent-encoded worst
 * case stays well under 2 KB. */
#define POST_MAX_BODY_LEN       2048U
#define WIFI_OFF_RESPONSE_DELAY 180U

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");
extern const uint8_t style_css_start[]  asm("_binary_style_css_start");
extern const uint8_t style_css_end[]    asm("_binary_style_css_end");
extern const uint8_t app_js_start[]     asm("_binary_app_js_start");
extern const uint8_t app_js_end[]       asm("_binary_app_js_end");

static httpd_handle_t s_httpd = NULL;

static esp_err_t http_get_root_handler(httpd_req_t *req)
{
    if (!web_api_require_config_access(req)) return ESP_OK; /* 403 sent */
    net_ap_note_user_activity(); /* page load = actual operation */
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
    if (!web_api_require_config_access(req)) return ESP_OK; /* 403 sent */
    net_ap_note_user_activity(); /* loaded once per page view, not polled */
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    char json[1024];
    if (web_config_build_json(&cfg, cloud_device_id(), json, sizeof(json)) < 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "config too large");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t send_text_status(httpd_req_t *req, const char *status,
                                  const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
}

typedef struct {
    const char *body;
    char *err_msg;
    size_t err_len;
} web_save_ctx_t;

/* Runs under the config mutex (net_mgr_update_config). */
static esp_err_t web_save_mutator(sys_config_t *candidate, void *vctx)
{
    web_save_ctx_t *ctx = (web_save_ctx_t *)vctx;
    if (web_form_apply(ctx->body, candidate, ctx->err_msg,
                       ctx->err_len) != ESP_OK ||
        web_config_validate(candidate, ctx->err_msg,
                            ctx->err_len) != ESP_OK) {
        return ESP_ERR_INVALID_ARG; /* -> HTTP 400, nothing saved */
    }
    return ESP_OK;
}

static esp_err_t http_post_save_handler(httpd_req_t *req)
{
    if (!web_api_require_config_access(req)) return ESP_OK; /* 403 sent */
    net_ap_note_user_activity(); /* save attempt; failure keeps AP open */
    char body[POST_MAX_BODY_LEN + 1U];
    if (!web_api_recv_post_body(req, body, sizeof(body))) {
        return send_text_status(req, HTTPD_400, "Invalid body");
    }
    /* RMW under the config mutex: form apply + validate + NVS + RAM
     * atomic vs switch/volume updates (no lost fields). */
    char err_msg[96] = "";
    web_save_ctx_t ctx = {.body = body, .err_msg = err_msg,
                          .err_len = sizeof(err_msg)};
    sys_config_t candidate;
    esp_err_t upd = net_mgr_update_config(web_save_mutator, &ctx,
                                          &candidate);
    if (upd == ESP_ERR_INVALID_ARG) {
        return send_text_status(req, HTTPD_400, err_msg);
    }
    if (upd != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "NVS save failed");
        return ESP_FAIL;
    }
    /* Reply first: on_config_saved closes the AP (T-05-02), and the
     * phone must receive the success response before the hotspot drops. */
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    esp_err_t send_err = httpd_resp_send(
        req, "設定已儲存成功！<a href='/'>返回</a>", HTTPD_RESP_USE_STRLEN);
    net_mode_ctrl_on_config_saved(&candidate);
    return send_err;
}

/* G-06A test connection: probes {base}/v1/health with Token +
 * device id only. No sensor data is sent and no storage is touched,
 * so unsynced records can never be deleted/marked by testing. */
static esp_err_t http_post_test_connection_handler(httpd_req_t *req)
{
    if (!web_api_require_config_access(req)) return ESP_OK; /* 403 sent */
    net_ap_note_user_activity();
    char msg[160];
    bool ok = cloud_test_connection(msg, sizeof(msg));
    char esc[224], json[320];
    web_json_escape(esc, sizeof(esc), msg);
    snprintf(json, sizeof(json),
             "{\"ok\":%s,\"implemented\":true,\"msg\":\"%s\"}",
             ok ? "true" : "false", esc);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t http_post_switch_handler(httpd_req_t *req)
{
    if (!web_api_require_config_access(req)) return ESP_OK; /* 403 sent */
    net_ap_note_user_activity();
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
    if (s_httpd != NULL) return ESP_OK;
    httpd_config_t httpd_cfg   = HTTPD_DEFAULT_CONFIG();
    httpd_cfg.core_id          = 0;
    httpd_cfg.stack_size       = 8192;
    httpd_cfg.max_open_sockets = 7;
    httpd_cfg.lru_purge_enable = true;
    httpd_cfg.max_uri_handlers = 16; /* + dashboard routes (T-05-05) */
    esp_err_t err = httpd_start(&s_httpd, &httpd_cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start 失敗: %s", esp_err_to_name(err));
        return err;
    }
    const httpd_uri_t uris[] = {
        { .uri = "/",                    .method = HTTP_GET,
          .handler = http_get_root_handler },
        { .uri = "/style.css",           .method = HTTP_GET,
          .handler = http_get_css_handler },
        { .uri = "/app.js",              .method = HTTP_GET,
          .handler = http_get_js_handler },
        { .uri = "/config",              .method = HTTP_GET,
          .handler = http_get_config_handler },
        { .uri = "/save",                .method = HTTP_POST,
          .handler = http_post_save_handler },
        { .uri = "/switch",              .method = HTTP_POST,
          .handler = http_post_switch_handler },
        { .uri = "/api/test_connection", .method = HTTP_POST,
          .handler = http_post_test_connection_handler },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        (void)httpd_register_uri_handler(s_httpd, &uris[i]);
    }
    (void)web_api_register_routes(s_httpd);
    (void)register_web_dashboard_routes(s_httpd); /* T-05-05 */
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
