/**
 * @file web_dashboard.c
 * @brief T-05-05: GET /api/status JSON + GET /dashboard page.
 *        Data gathering only; JSON assembly is the pure
 *        web_dashboard_core.h (host-tested). Sources: live-cache
 *        snapshot via the get_sys_status hook (app_status.c), EEPROM/
 *        SD via the get_storage_status hook, STA IP/RSSI from the net
 *        layer. Polling deliberately does NOT note user activity, so
 *        an open dashboard cannot keep the setup AP alive (T-05-02).
 */
#include "net_manager_priv.h"
#include "web_api.h"
#include "web_dashboard_core.h"
#include <string.h>
#include "esp_http_server.h"
#include "esp_wifi.h"

static esp_err_t http_get_api_status_handler(httpd_req_t *req)
{
    /* No net_ap_note_user_activity(): background polling (T-05-02). */
    sys_status_snapshot_t snap = {0};
    (void)net_mgr_get_sys_status(&snap);
    uint16_t eeprom_cnt = 0;
    bool sd_mounted = false;
    uint32_t sd_free_mb = 0;
    net_mgr_query_storage_status(&eeprom_cnt, &sd_mounted, &sd_free_mb);

    web_dashboard_data_t d = {0};
    d.sht41_valid = snap.sht41_valid;
    d.temp_c = snap.temp_c;
    d.humi_pct = snap.humi_pct;
    d.gy30_valid = snap.gy30_valid;
    d.lux = snap.lux;
    d.sgp41_valid = snap.sgp41_valid;
    d.sgp41_warmup = snap.sgp41_warmup;
    d.sgp41_warn = snap.sgp41_warn;
    d.voc_index = snap.voc_index;
    d.nox_index = snap.nox_index;
    d.eeprom_count = eeprom_cnt;
    d.sd_mounted = sd_mounted;
    d.sd_free_mb = sd_free_mb;
    d.sync_pending = snap.sync_pending;
    strncpy(d.device_id, cloud_device_id(), sizeof(d.device_id) - 1U);
    if (net_mgr_is_sta_connected()) {
        net_mode_last_ip_copy(d.ip, sizeof(d.ip));
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            d.rssi_valid = true;
            d.rssi = ap.rssi;
        }
    }
    char json[512];
    if (web_dashboard_build_json(&d, json, sizeof(json)) < 0) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "status too large");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
}

/* Lightweight standalone dashboard: polls /api/status every 2 s.
 * Invalid/warmup sensors render as "--"/"暖機中", never fake values. */
static const char DASHBOARD_HTML[] =
    "<!DOCTYPE html><html lang=\"zh-Hant\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Xiaozhi Dashboard</title><style>"
    "body{font-family:system-ui,sans-serif;margin:16px;background:#111;color:#eee}"
    ".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:12px}"
    ".box{background:#222;border-radius:12px;padding:14px}"
    ".k{color:#9aa;font-size:13px}.v{font-size:28px;margin-top:4px}"
    ".warn{color:#ff5252}.sub{color:#9aa;font-size:13px;margin-top:12px}"
    "</style></head><body><h1>Xiaozhi 即時儀表板</h1>"
    "<div class=\"grid\" id=\"g\"></div><div class=\"sub\" id=\"sub\"></div>"
    "<script>"
    "const F=[['temp','溫度 °C'],['humi','濕度 %'],['lux','照度 lx'],"
    "['voc','VOC'],['nox','NOx'],['eeprom_pct','EEPROM %'],"
    "['sync_pending','待同步'],['sd_free_mb','SD 剩餘 MB'],['rssi','RSSI dBm']];"
    "async function tick(){try{const r=await fetch('/api/status',{cache:'no-store'});"
    "const d=await r.json();"
    "document.getElementById('g').innerHTML=F.map(([k,label])=>{"
    "let v=d[k];if(v===null||v===undefined)v=(k==='voc'||k==='nox')&&d.sgp41_warmup?'暖機中':'--';"
    "const cls=(k==='voc'||k==='nox')&&d.sgp41_warn?'v warn':'v';"
    "return '<div class=\"box\"><div class=\"k\">'+label+'</div><div class=\"'+cls+'\">'+v+'</div></div>';}).join('');"
    "document.getElementById('sub').textContent="
    "(d.sgp41_warn?'⚠ SGP41 空氣品質警戒 ':'')+'IP: '+(d.ip||'未連線')"
    "+' · EEPROM '+d.eeprom_count+' 筆 · SD '+(d.sd_mounted?'已掛載':'未掛載')+' · '+(d.device_id||'');"
    "}catch(e){document.getElementById('sub').textContent='連線中斷（熱點可能已關閉）';}}"
    "tick();setInterval(tick,2000);"
    "</script></body></html>";

static esp_err_t http_get_dashboard_handler(httpd_req_t *req)
{
    /* Page load counts as AP activity only from the AP itself;
     * LAN dashboard viewing must not keep the hotspot alive. */
    if (web_api_is_config_origin(req)) net_ap_note_user_activity();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, DASHBOARD_HTML, HTTPD_RESP_USE_STRLEN);
}

esp_err_t register_web_dashboard_routes(httpd_handle_t server)
{
    if (server == NULL) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t uris[] = {
        { .uri = "/api/status", .method = HTTP_GET,
          .handler = http_get_api_status_handler },
        { .uri = "/dashboard",  .method = HTTP_GET,
          .handler = http_get_dashboard_handler },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        esp_err_t err = httpd_register_uri_handler(server, &uris[i]);
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}
