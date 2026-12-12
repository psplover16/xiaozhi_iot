/**
 * @file net_wifi_apply.c
 * @brief T-05-01: applies Wi-Fi mode transitions (STA / APSTA setup AP /
 *        off) decided by ap_setup_plan(). Split out of net_mode_ctrl.c
 *        (>300 lines, G-11 spirit); shared transition state is exposed
 *        to net_mode_ctrl.c via net_mode_state() in the private header.
 */
#include "net_manager_priv.h"

#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "esp_wifi.h"
#include "esp_log.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
#include "wifi_retry_core.h"

static const char *TAG = "net_wifi_apply";

#define MDNS_HOSTNAME       "xiaozhi"

static net_mode_state_t s_state = {
    .wifi_state = WIFI_CONN_STATE_OFF,
    .wifi_dirty = false,
    .sta_link = AP_STA_LINK_DOWN,
};

net_mode_state_t *net_mode_state(void)
{
    return &s_state;
}

/* last_ip spinlock-guarded copy helpers (httpd/event/net readers). */
static portMUX_TYPE s_ip_lock = portMUX_INITIALIZER_UNLOCKED;
void net_mode_last_ip_set(const char *ip)
{
    taskENTER_CRITICAL(&s_ip_lock);
    strncpy(s_state.last_ip, ip ? ip : "", sizeof(s_state.last_ip) - 1U);
    s_state.last_ip[sizeof(s_state.last_ip) - 1U] = '\0';
    taskEXIT_CRITICAL(&s_ip_lock);
}
void net_mode_last_ip_clear(void) { net_mode_last_ip_set(""); }
void net_mode_last_ip_copy(char *out, size_t out_len)
{
    if (!out || out_len == 0) return;
    taskENTER_CRITICAL(&s_ip_lock);
    strncpy(out, s_state.last_ip, out_len - 1U);
    out[out_len - 1U] = '\0';
    taskEXIT_CRITICAL(&s_ip_lock);
}

/* Transition failure retry with backoff (wifi_retry_core.h). */
static wifi_retry_t s_retry = {0};
static portMUX_TYPE s_retry_lock = portMUX_INITIALIZER_UNLOCKED;
static int64_t retry_now_ms(void) { return esp_timer_get_time() / 1000LL; }
void net_wifi_retry_schedule(const char *what, esp_err_t err)
{
    taskENTER_CRITICAL(&s_retry_lock);
    int64_t delay = wifi_retry_schedule(&s_retry, retry_now_ms());
    uint32_t attempts = s_retry.attempts;
    taskEXIT_CRITICAL(&s_retry_lock);
    if (delay > 0) {
        ESP_LOGW(TAG, "%s failed (%s): retry %lu/%u in %lld ms", what,
                 esp_err_to_name(err), (unsigned long)attempts,
                 WIFI_RETRY_MAX_ATTEMPTS, (long long)delay);
    } else {
        ESP_LOGE(TAG, "%s failed (%s): retry budget exhausted, "
                 "waiting for next explicit request", what,
                 esp_err_to_name(err));
    }
}
void net_wifi_retry_reset(void)
{
    taskENTER_CRITICAL(&s_retry_lock);
    wifi_retry_reset(&s_retry);
    taskEXIT_CRITICAL(&s_retry_lock);
}
void net_wifi_retry_poll(void)
{
    taskENTER_CRITICAL(&s_retry_lock);
    bool due = wifi_retry_due(&s_retry, retry_now_ms());
    if (due) s_retry.active = false;
    taskEXIT_CRITICAL(&s_retry_lock);
    if (due) {
        /* Force a full re-apply: transition state may be inconsistent. */
        atomic_store(&s_state.sta_reconfig, true);
        atomic_store(&s_state.wifi_dirty, true);
    }
}

void net_mode_ctrl_ensure_web_mdns(void)
{
    if (!atomic_load(&s_state.mdns_started)) {
        if (mdns_init() != ESP_OK) {
            ESP_LOGW(TAG, "mDNS init failed");
            return;
        }
        (void)mdns_instance_name_set("Xiaozhi IoT Node");
        (void)mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
        atomic_store(&s_state.mdns_started, true);
    }
    (void)mdns_hostname_set(MDNS_HOSTNAME);
    (void)web_config_httpd_start();
}

static void stop_mdns(void)
{
    if (atomic_exchange(&s_state.mdns_started, false)) {
        mdns_free();
    }
}

void net_mode_ctrl_mark_dirty(void)
{
    net_wifi_retry_reset(); /* explicit request: fresh retry budget */
    atomic_store(&s_state.wifi_dirty, true);
}

/* Optimistic wifi_conn_state from request/link state (pre-apply). */
void net_mode_ctrl_refresh_state(void)
{
    wifi_conn_state_t st;
    if (!net_switch_wifi()) {
        st = WIFI_CONN_STATE_OFF;
    } else if (atomic_load(&s_state.sta_link) == AP_STA_LINK_CONNECTED) {
        st = WIFI_CONN_STATE_CONNECTED; /* AP may also be up (APSTA) */
    } else if (net_mode_is_ap_setup_active()) {
        st = WIFI_CONN_STATE_AP_SETUP;
    } else {
        sys_config_t cfg;
        net_mgr_get_config_copy(&cfg);
        st = (cfg.wifi_ssid[0] != '\0') ? WIFI_CONN_STATE_CONNECTING
                                        : WIFI_CONN_STATE_OFF;
    }
    atomic_store(&s_state.wifi_state, st);
}

static void wifi_stop_expect_disconnect(void)
{
    if (atomic_load(&s_state.sta_link) != AP_STA_LINK_DOWN) {
        atomic_fetch_add(&s_state.suppress_disconnect, 1);
    }
    (void)esp_wifi_stop();
    atomic_store(&s_state.wifi_started, false);
    atomic_store(&s_state.sta_link, AP_STA_LINK_DOWN);
    net_mgr_set_sta_connected(false, NULL);
    net_mode_last_ip_clear();
    net_ap_set_running(false);
}

static esp_err_t set_ap_config_open(void)
{
    wifi_config_t ap_cfg = {0};
    strncpy((char *)ap_cfg.ap.ssid, NET_AP_SETUP_SSID,
            sizeof(ap_cfg.ap.ssid) - 1U);
    ap_cfg.ap.ssid_len = (uint8_t)strlen(NET_AP_SETUP_SSID);
    ap_cfg.ap.channel = 1; /* APSTA: driver follows STA channel when linked */
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN; /* open hotspot, no password */
    ap_cfg.ap.password[0] = '\0';
    return esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
}

static esp_err_t set_sta_config(const sys_config_t *cfg)
{
    wifi_config_t sta_cfg = {0};
    strncpy((char *)sta_cfg.sta.ssid, cfg->wifi_ssid,
            sizeof(sta_cfg.sta.ssid) - 1U);
    strncpy((char *)sta_cfg.sta.password, cfg->wifi_pass,
            sizeof(sta_cfg.sta.password) - 1U);
    sta_cfg.sta.threshold.authmode = (cfg->wifi_pass[0] != '\0')
                                         ? WIFI_AUTH_WPA2_PSK
                                         : WIFI_AUTH_OPEN;
    return esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
}

void net_mode_ctrl_notify_sta_mode(const sys_config_t *cfg)
{
    bool cloud_on = net_switch_cloud();
    char last_ip[20];
    net_mode_last_ip_copy(last_ip, sizeof(last_ip));
    if (atomic_load(&s_state.sta_link) == AP_STA_LINK_CONNECTED &&
        last_ip[0] != '\0') {
        char disp[32];
        net_manager_format_ip_display(last_ip, cloud_on, disp, sizeof(disp));
        net_mgr_notify_mode(cloud_on ? NET_MODE_ONLINE : NET_MODE_WEB_CFG, disp);
    } else {
        net_mgr_notify_mode(cloud_on ? NET_MODE_ONLINE : NET_MODE_WEB_CFG,
                            cfg->wifi_ssid);
    }
}

/* First failing step wins; caller schedules backoff retry instead of
 * silently leaving Wi-Fi in a half-applied mode. */
static esp_err_t apply_plan(const ap_plan_t *plan, const sys_config_t *cfg,
                            bool has_ssid)
{
    esp_err_t err = ESP_OK;
    if (plan->mode == AP_PLAN_MODE_NULL) {
        web_config_stop();
        stop_mdns();
        wifi_stop_expect_disconnect();
        err = esp_wifi_set_mode(WIFI_MODE_NULL);
        if (err == ESP_OK) {
            atomic_store(&s_state.wifi_state, WIFI_CONN_STATE_OFF);
            net_mgr_notify_mode(NET_MODE_OFFLINE, "OFFLINE");
            ESP_LOGI(TAG, "Wi-Fi off / AP exited, no STA SSID (MODE_NULL)");
        }
        return err;
    }
    if (plan->mode == AP_PLAN_MODE_APSTA) {
        if (plan->restart_wifi) {
            wifi_stop_expect_disconnect();
            err = esp_wifi_set_mode(WIFI_MODE_APSTA);
            if (err == ESP_OK) err = set_ap_config_open();
            if (err == ESP_OK && has_ssid) err = set_sta_config(cfg);
            if (err == ESP_OK) err = esp_wifi_start();
            if (err == ESP_OK) {
                atomic_store(&s_state.wifi_started, true);
                if (plan->connect_sta)
                    atomic_store(&s_state.sta_link, AP_STA_LINK_CONNECTING);
            }
        } else { /* gentle: STA link and cloud traffic stay up */
            err = esp_wifi_set_mode(WIFI_MODE_APSTA);
            if (err == ESP_OK) err = set_ap_config_open();
        }
        if (err != ESP_OK) return err;
        net_ap_set_running(true);
        (void)web_config_httpd_start();
        net_mode_ctrl_ensure_web_mdns();
        net_mode_ctrl_refresh_state();
        net_mgr_notify_mode(NET_MODE_WEB_CFG, NET_AP_SETUP_IP);
        ESP_LOGI(TAG, "AP setup up: open %s at %s (APSTA, STA %s)",
                 NET_AP_SETUP_SSID, NET_AP_SETUP_IP,
                 plan->keep_sta_link ? "kept connected" : "reconnecting/idle");
        return ESP_OK;
    }
    /* AP_PLAN_MODE_STA */
    if (plan->restart_wifi) {
        wifi_stop_expect_disconnect();
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) err = set_sta_config(cfg);
        if (err == ESP_OK) err = esp_wifi_start();
        if (err == ESP_OK) {
            atomic_store(&s_state.wifi_started, true);
            atomic_store(&s_state.sta_link, AP_STA_LINK_CONNECTING);
        }
    } else { /* gentle APSTA->STA: only the AP goes away */
        err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) net_ap_set_running(false);
    }
    if (err != ESP_OK) return err;
    (void)web_config_httpd_start(); /* LAN dashboard stays available */
    net_mode_ctrl_refresh_state();
    net_mode_ctrl_notify_sta_mode(cfg);
    ESP_LOGI(TAG, "STA-only mode (AP off, STA %s)",
             plan->keep_sta_link ? "kept connected" : "connecting");
    return ESP_OK;
}

void net_mode_ctrl_apply_transition(void)
{
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    bool has_ssid = (cfg.wifi_ssid[0] != '\0');
    bool wifi_on = net_switch_wifi();
    ap_plan_input_t in = {
        .wifi_on = wifi_on,
        .ap_wanted = wifi_on && net_ap_wanted(has_ssid),
        .has_ssid = has_ssid,
        .sta_link = (ap_sta_link_t)atomic_load(&s_state.sta_link),
        .sta_running = atomic_load(&s_state.wifi_started),
        .ap_running = net_ap_is_running(),
        .sta_reconfig = atomic_exchange(&s_state.sta_reconfig, false),
    };
    ap_plan_t plan = ap_setup_plan(&in);
    atomic_store(&s_state.sta_retry_cnt, 0);
    sync_engine_lock_live();
    if (plan.no_change) {
        net_wifi_retry_reset();
        net_mode_ctrl_refresh_state();
        return;
    }
    esp_err_t err = apply_plan(&plan, &cfg, has_ssid);
    if (err != ESP_OK) {
        net_wifi_retry_schedule("wifi transition", err);
        net_mode_ctrl_refresh_state(); /* state stays CONNECTING/AP_SETUP */
        return;
    }
    net_wifi_retry_reset();
}
