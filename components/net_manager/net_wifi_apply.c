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

void net_mode_ctrl_ensure_web_mdns(void)
{
    if (!s_state.mdns_started) {
        if (mdns_init() != ESP_OK) {
            ESP_LOGW(TAG, "mDNS init failed");
            return;
        }
        (void)mdns_instance_name_set("Xiaozhi IoT Node");
        (void)mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
        s_state.mdns_started = true;
    }
    (void)mdns_hostname_set(MDNS_HOSTNAME);
    (void)web_config_httpd_start();
}

static void stop_mdns(void)
{
    if (s_state.mdns_started) {
        mdns_free();
        s_state.mdns_started = false;
    }
}

void net_mode_ctrl_mark_dirty(void)
{
    atomic_store(&s_state.wifi_dirty, true);
}

/* Optimistic wifi_conn_state from request/link state (pre-apply). */
void net_mode_ctrl_refresh_state(void)
{
    wifi_conn_state_t st;
    if (!net_switch_wifi()) {
        st = WIFI_CONN_STATE_OFF;
    } else if (s_state.sta_link == AP_STA_LINK_CONNECTED) {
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
    if (s_state.sta_link != AP_STA_LINK_DOWN) {
        s_state.suppress_disconnect++;
    }
    (void)esp_wifi_stop();
    s_state.wifi_started = false;
    s_state.sta_link = AP_STA_LINK_DOWN;
    net_mgr_set_sta_connected(false, NULL);
    s_state.last_ip[0] = '\0';
    net_ap_set_running(false);
}

static void set_ap_config_open(void)
{
    wifi_config_t ap_cfg = {0};
    strncpy((char *)ap_cfg.ap.ssid, NET_AP_SETUP_SSID,
            sizeof(ap_cfg.ap.ssid) - 1U);
    ap_cfg.ap.ssid_len = (uint8_t)strlen(NET_AP_SETUP_SSID);
    ap_cfg.ap.channel = 1; /* APSTA: driver follows STA channel when linked */
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN; /* open hotspot, no password */
    ap_cfg.ap.password[0] = '\0';
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
}

static void set_sta_config(const sys_config_t *cfg)
{
    wifi_config_t sta_cfg = {0};
    strncpy((char *)sta_cfg.sta.ssid, cfg->wifi_ssid,
            sizeof(sta_cfg.sta.ssid) - 1U);
    strncpy((char *)sta_cfg.sta.password, cfg->wifi_pass,
            sizeof(sta_cfg.sta.password) - 1U);
    sta_cfg.sta.threshold.authmode = (cfg->wifi_pass[0] != '\0')
                                         ? WIFI_AUTH_WPA2_PSK
                                         : WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
}

void net_mode_ctrl_notify_sta_mode(const sys_config_t *cfg)
{
    bool cloud_on = net_switch_cloud();
    if (s_state.sta_link == AP_STA_LINK_CONNECTED && s_state.last_ip[0] != '\0') {
        char disp[32];
        net_manager_format_ip_display(s_state.last_ip, cloud_on, disp, sizeof(disp));
        net_mgr_notify_mode(cloud_on ? NET_MODE_ONLINE : NET_MODE_WEB_CFG, disp);
    } else {
        net_mgr_notify_mode(cloud_on ? NET_MODE_ONLINE : NET_MODE_WEB_CFG,
                            cfg->wifi_ssid);
    }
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
        .sta_link = s_state.sta_link,
        .sta_running = s_state.wifi_started,
        .ap_running = net_ap_is_running(),
        .sta_reconfig = s_state.sta_reconfig,
    };
    ap_plan_t plan = ap_setup_plan(&in);
    s_state.sta_reconfig = false;
    s_state.sta_retry_cnt = 0;
    sync_engine_lock_live();

    if (plan.no_change) {
        net_mode_ctrl_refresh_state();
        return;
    }
    if (plan.mode == AP_PLAN_MODE_NULL) {
        web_config_stop();
        stop_mdns();
        wifi_stop_expect_disconnect();
        (void)esp_wifi_set_mode(WIFI_MODE_NULL);
        atomic_store(&s_state.wifi_state, WIFI_CONN_STATE_OFF);
        net_mgr_notify_mode(NET_MODE_OFFLINE, "OFFLINE");
        ESP_LOGI(TAG, "Wi-Fi off / AP exited with no STA SSID (WIFI_MODE_NULL)");
        return;
    }
    if (plan.mode == AP_PLAN_MODE_APSTA) {
        if (plan.restart_wifi) {
            wifi_stop_expect_disconnect();
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_APSTA));
            set_ap_config_open();
            if (has_ssid) {
                set_sta_config(&cfg);
            }
            if (esp_wifi_start() == ESP_OK) {
                s_state.wifi_started = true;
                if (plan.connect_sta) {
                    s_state.sta_link = AP_STA_LINK_CONNECTING; /* STA_START connects */
                }
            }
        } else { /* gentle: STA link and cloud traffic stay up */
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_APSTA));
            set_ap_config_open();
        }
        net_ap_set_running(true);
        (void)web_config_httpd_start();
        net_mode_ctrl_ensure_web_mdns();
        net_mode_ctrl_refresh_state();
        net_mgr_notify_mode(NET_MODE_WEB_CFG, NET_AP_SETUP_IP);
        ESP_LOGI(TAG, "AP setup up: open %s at %s (APSTA, STA %s)",
                 NET_AP_SETUP_SSID, NET_AP_SETUP_IP,
                 plan.keep_sta_link ? "kept connected" : "reconnecting/idle");
        return;
    }
    /* AP_PLAN_MODE_STA */
    if (plan.restart_wifi) {
        wifi_stop_expect_disconnect();
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_STA));
        set_sta_config(&cfg);
        if (esp_wifi_start() == ESP_OK) {
            s_state.wifi_started = true;
            s_state.sta_link = AP_STA_LINK_CONNECTING; /* STA_START connects */
        }
    } else { /* gentle APSTA->STA: only the AP goes away */
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_STA));
        net_ap_set_running(false);
    }
    (void)web_config_httpd_start(); /* LAN dashboard stays available */
    net_mode_ctrl_refresh_state();
    net_mode_ctrl_notify_sta_mode(&cfg);
    ESP_LOGI(TAG, "STA-only mode (AP off, STA %s)",
             plan.keep_sta_link ? "kept connected" : "connecting");
}

