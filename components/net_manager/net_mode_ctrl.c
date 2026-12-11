#include "net_manager_priv.h"

#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "mdns.h"

static const char *TAG = "net_mode_ctrl";

#define STA_MAX_RETRY_COUNT     3U
#define SOFTAP_DEFAULT_SSID     "Xiaozhi_Setup"
#define SOFTAP_DEFAULT_PASS     "12345678"
#define MDNS_HOSTNAME           "xiaozhi"

static atomic_int       s_wifi_state     = WIFI_CONN_STATE_OFF;
static atomic_bool      s_is_ap_mode     = false;
static atomic_bool      s_wifi_dirty     = false;

static bool             s_force_ap_setup = false;
static bool             s_mdns_started   = false;
static uint8_t          s_sta_retry_cnt  = 0;
static char             s_last_ip[20]    = {0};

static bool             s_delayed_wifi_pending  = false;
static bool             s_delayed_wifi_target   = false;
static TickType_t       s_delayed_wifi_deadline = 0;


static void start_or_update_mdns(void)
{
    if (!s_mdns_started) {
        if (mdns_init() != ESP_OK) {
            ESP_LOGW(TAG, "mDNS 初始化失敗");
            return;
        }
        (void)mdns_instance_name_set("Xiaozhi IoT Node");
        (void)mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
        s_mdns_started = true;
    }
    (void)mdns_hostname_set(MDNS_HOSTNAME);
}

static void stop_mdns(void)
{
    if (s_mdns_started) {
        mdns_free();
        s_mdns_started = false;
    }
}

static void enter_softap_mode(void)
{
    (void)esp_wifi_stop();
    net_mgr_set_sta_connected(false, NULL);
    s_last_ip[0] = '\0';

    wifi_config_t ap_cfg = {0};
    strncpy((char *)ap_cfg.ap.ssid, SOFTAP_DEFAULT_SSID, sizeof(ap_cfg.ap.ssid) - 1U);
    strncpy((char *)ap_cfg.ap.password, SOFTAP_DEFAULT_PASS, sizeof(ap_cfg.ap.password) - 1U);
    ap_cfg.ap.ssid_len       = (uint8_t)strlen(SOFTAP_DEFAULT_SSID);
    ap_cfg.ap.channel        = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode       = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    if (esp_wifi_start() == ESP_OK) {
        atomic_store(&s_is_ap_mode, true);
        atomic_store(&s_wifi_state, WIFI_CONN_STATE_AP_SETUP);
        (void)web_config_httpd_start();
        start_or_update_mdns();
        net_mgr_notify_mode(NET_MODE_WEB_CFG, "192.168.4.1");
        ESP_LOGI(TAG, "已啟動 SoftAP 配網: SSID=%s, IP=192.168.4.1", SOFTAP_DEFAULT_SSID);
    }
}

static void apply_wifi_transition(void)
{
    bool wifi_on = net_switch_wifi();
    s_sta_retry_cnt = 0;
    sync_engine_lock_live();

    if (!wifi_on) {
        s_force_ap_setup = false;
        web_config_stop();
        stop_mdns();
        (void)esp_wifi_stop();
        (void)esp_wifi_set_mode(WIFI_MODE_NULL);
        net_mgr_set_sta_connected(false, NULL);
        s_last_ip[0] = '\0';
        atomic_store(&s_is_ap_mode, false);
        atomic_store(&s_wifi_state, WIFI_CONN_STATE_OFF);
        net_mgr_notify_mode(NET_MODE_OFFLINE, "OFFLINE");
        ESP_LOGI(TAG, "區網 Wi-Fi 已關閉 (WIFI_MODE_NULL)");
        return;
    }

    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);

    if (s_force_ap_setup || cfg.wifi_ssid[0] == '\0') {
        s_force_ap_setup = false;
        enter_softap_mode();
        return;
    }

    (void)esp_wifi_stop();
    net_mgr_set_sta_connected(false, NULL);
    s_last_ip[0] = '\0';
    atomic_store(&s_is_ap_mode, false);
    atomic_store(&s_wifi_state, WIFI_CONN_STATE_CONNECTING);

    wifi_config_t sta_cfg = {0};
    strncpy((char *)sta_cfg.sta.ssid, cfg.wifi_ssid, sizeof(sta_cfg.sta.ssid) - 1U);
    strncpy((char *)sta_cfg.sta.password, cfg.wifi_pass, sizeof(sta_cfg.sta.password) - 1U);
    sta_cfg.sta.threshold.authmode = (cfg.wifi_pass[0] != '\0') ? WIFI_AUTH_WPA2_PSK
                                                                : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_start());
    (void)web_config_httpd_start();

    net_mode_t disp_mode = net_switch_cloud() ? NET_MODE_ONLINE : NET_MODE_WEB_CFG;
    net_mgr_notify_mode(disp_mode, cfg.wifi_ssid);
}

void net_mode_ctrl_init(bool force_ap_setup)
{
    net_switch_init_from_config();
    net_button_init(force_ap_setup);

    if (force_ap_setup) {
        net_mode_ctrl_force_ap_setup();
    } else {
        s_force_ap_setup = false;
        atomic_store(&s_wifi_dirty, true);
    }
}

void net_mode_ctrl_force_ap_setup(void)
{
    s_force_ap_setup = true;
    if (!net_switch_wifi()) {
        (void)net_manager_set_wifi_enabled(true);
    }
    s_force_ap_setup = true;
    atomic_store(&s_is_ap_mode, true);
    atomic_store(&s_wifi_state, WIFI_CONN_STATE_AP_SETUP);
    atomic_store(&s_wifi_dirty, true);
}

void net_mode_ctrl_poll(void)
{
    TickType_t now = xTaskGetTickCount();

    if (s_delayed_wifi_pending &&
        (int32_t)(now - s_delayed_wifi_deadline) >= 0) {
        s_delayed_wifi_pending = false;
        (void)net_manager_set_wifi_enabled(s_delayed_wifi_target);
    }

    if (atomic_exchange(&s_wifi_dirty, false)) {
        apply_wifi_transition();
    }

    net_switch_persist_poll();
}

void net_mode_ctrl_on_sta_start(void)
{
    if (net_switch_wifi() && !atomic_load(&s_is_ap_mode)) {
        (void)esp_wifi_connect();
    }
}

void net_mode_ctrl_on_sta_disconnected(void)
{
    net_mgr_set_sta_connected(false, NULL);
    s_last_ip[0] = '\0';
    sync_engine_lock_live();

    if (!net_switch_wifi() || atomic_load(&s_is_ap_mode)) {
        return;
    }

    atomic_store(&s_wifi_state, WIFI_CONN_STATE_CONNECTING);
    if (s_sta_retry_cnt < STA_MAX_RETRY_COUNT) {
        s_sta_retry_cnt++;
        (void)esp_wifi_connect();
    } else {
        ESP_LOGW(TAG, "STA 連續斷線達 %u 次，轉入 SoftAP 備援配網", STA_MAX_RETRY_COUNT);
        enter_softap_mode();
    }
}

void net_mode_ctrl_on_got_ip(const char *ip_str)
{
    s_sta_retry_cnt = 0;
    atomic_store(&s_is_ap_mode, false);
    atomic_store(&s_wifi_state, WIFI_CONN_STATE_CONNECTED);

    if (ip_str != NULL) {
        strncpy(s_last_ip, ip_str, sizeof(s_last_ip) - 1U);
        s_last_ip[sizeof(s_last_ip) - 1U] = '\0';
    }
    net_mgr_set_sta_connected(true, s_last_ip);
    (void)web_config_httpd_start();
    start_or_update_mdns();

    bool cloud_on = net_switch_cloud();
    char disp[32];
    net_manager_format_ip_display(s_last_ip, cloud_on, disp, sizeof(disp));
    net_mgr_notify_mode(cloud_on ? NET_MODE_ONLINE : NET_MODE_WEB_CFG, disp);

    if (cloud_on) {
        net_mgr_notify_got_ip();
        net_mgr_trigger_history_sync();
    }
}

void net_mode_ctrl_on_config_saved(const sys_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    /* cfg 已由 net_mgr_save_config 寫入 NVS；開關以 cfg 為單一真相同步快取，
       不再因 server_url 非空而自動改 cloud 開關。 */
    net_switch_sync_from_config();
    net_mgr_notify_config_saved(cfg); /* eeprom_warn_pct 等即時生效 */
    if (cfg->wifi_ssid[0] != '\0' && cfg->wifi_enabled != 0U) {
        s_force_ap_setup = false;
        atomic_store(&s_wifi_dirty, true);
    }
}

void net_mode_ctrl_set_wifi_delayed(bool enabled, uint32_t delay_ms)
{
    s_delayed_wifi_target   = enabled;
    s_delayed_wifi_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(delay_ms);
    s_delayed_wifi_pending  = true;
}

bool net_mode_ctrl_is_ap_mode(void)
{
    return atomic_load(&s_is_ap_mode);
}

bool net_mode_ctrl_is_cloud_active(void)
{
    return net_switch_wifi() &&
           net_switch_cloud() &&
           (atomic_load(&s_wifi_state) == WIFI_CONN_STATE_CONNECTED);
}

void net_mode_ctrl_on_wifi_switch(bool prev, bool enabled)
{
    if (!enabled) {
        s_force_ap_setup = false;
        atomic_store(&s_is_ap_mode, false);
        atomic_store(&s_wifi_state, WIFI_CONN_STATE_OFF);
    } else if (!prev || atomic_load(&s_is_ap_mode) ||
               atomic_load(&s_wifi_state) == WIFI_CONN_STATE_OFF) {
        if (!s_force_ap_setup) {
            atomic_store(&s_is_ap_mode, false);
        }
        atomic_store(&s_wifi_state, WIFI_CONN_STATE_CONNECTING);
    }
    atomic_store(&s_wifi_dirty, true);
}

wifi_conn_state_t net_manager_get_wifi_state(void)
{
    return (wifi_conn_state_t)atomic_load(&s_wifi_state);
}

void net_mode_ctrl_on_cloud_switch(bool prev, bool enabled)
{
    if (!enabled) {
        net_manager_abort_voice_stream();
        sync_engine_lock_live();
    }
    if (prev != enabled && net_switch_wifi() &&
        atomic_load(&s_wifi_state) == WIFI_CONN_STATE_CONNECTED) {
        char disp[32];
        net_manager_format_ip_display(s_last_ip, enabled, disp, sizeof(disp));
        net_mgr_notify_mode(enabled ? NET_MODE_ONLINE : NET_MODE_WEB_CFG, disp);
        if (enabled) {
            net_mgr_notify_got_ip();
            net_mgr_trigger_history_sync();
        }
    }
}
