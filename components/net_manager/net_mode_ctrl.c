/**
 * @file net_mode_ctrl.c
 * @brief Wi-Fi/STA event handling and switch glue. Mode transitions are
 *        applied by net_wifi_apply.c; AP request state is net_ap_setup.c.
 */
#include "net_manager_priv.h"

#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_wifi.h"
#include "esp_log.h"

static const char *TAG = "net_mode_ctrl";
#define STA_MAX_RETRY_COUNT 3U

static bool       s_delayed_wifi_pending = false;
static bool       s_delayed_wifi_target = false;
static TickType_t s_delayed_wifi_deadline = 0;

void net_mode_ctrl_init(bool boot_btn_pressed)
{
    net_switch_init_from_config();
    /* G-09: boot hold is the Unity-menu gesture (main.c), separated
     * from daily gestures by the wait-release guard; it does not force
     * the setup AP. First-setup AP still auto-opens if no SSID. */
    net_button_init(boot_btn_pressed);
    net_mode_ctrl_mark_dirty(); /* STA, or auto first-setup if no SSID */
}

void net_mode_ctrl_force_ap_setup(void)
{
    (void)net_mode_enter_ap_setup();
}

void net_mode_ctrl_poll(void)
{
    TickType_t now = xTaskGetTickCount();
    if (s_delayed_wifi_pending &&
        (int32_t)(now - s_delayed_wifi_deadline) >= 0) {
        s_delayed_wifi_pending = false;
        (void)net_manager_set_wifi_enabled(s_delayed_wifi_target);
    }
    net_ap_poll(); /* T-05-02 idle timeout / save-exit */
    net_wifi_retry_poll(); /* failed transition backoff retry */
    if (atomic_exchange(&net_mode_state()->wifi_dirty, false)) {
        net_mode_ctrl_apply_transition();
    }
    net_switch_persist_poll();
}

void net_mode_ctrl_on_sta_start(void)
{
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    if (net_switch_wifi() && cfg.wifi_ssid[0] != '\0' &&
        atomic_load(&net_mode_state()->sta_link) != AP_STA_LINK_CONNECTED) {
        atomic_store(&net_mode_state()->sta_link, AP_STA_LINK_CONNECTING);
        esp_err_t err = esp_wifi_connect(); /* also in APSTA */
        if (err != ESP_OK) net_wifi_retry_schedule("sta connect", err);
    }
}

void net_mode_ctrl_on_sta_disconnected(void)
{
    net_mgr_set_sta_connected(false, NULL);
    net_mode_last_ip_clear();
    sync_engine_lock_live();
    int suppress = atomic_load(&net_mode_state()->suppress_disconnect);
    if (suppress > 0 &&
        atomic_compare_exchange_strong(&net_mode_state()->suppress_disconnect,
                                       &suppress, suppress - 1)) {
        atomic_store(&net_mode_state()->sta_link, AP_STA_LINK_DOWN);
        return; /* our own restart/off transition */
    }
    atomic_store(&net_mode_state()->sta_link, AP_STA_LINK_DOWN);
    if (!net_switch_wifi()) {
        return;
    }
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    if (cfg.wifi_ssid[0] == '\0') {
        net_mode_ctrl_refresh_state(); /* AP-only first setup, no STA retry */
        return;
    }
    int retries = atomic_fetch_add(&net_mode_state()->sta_retry_cnt, 1);
    if (retries < (int)STA_MAX_RETRY_COUNT) {
        atomic_store(&net_mode_state()->sta_link, AP_STA_LINK_CONNECTING);
        net_mode_ctrl_refresh_state();
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) net_wifi_retry_schedule("sta reconnect", err);
    } else if (!net_mode_is_ap_setup_active()) {
        ESP_LOGW(TAG, "STA disconnected %u times, opening setup AP fallback",
                 STA_MAX_RETRY_COUNT);
        (void)net_ap_enter_fallback(); /* no daily idle timeout */
    } else {
        ESP_LOGW(TAG, "STA unreachable, setup AP stays up for reconfigure");
        net_mode_ctrl_refresh_state();
    }
}

void net_mode_ctrl_on_got_ip(const char *ip_str)
{
    atomic_store(&net_mode_state()->sta_retry_cnt, 0);
    atomic_store(&net_mode_state()->sta_link, AP_STA_LINK_CONNECTED);
    net_wifi_retry_reset();
    if (ip_str != NULL) net_mode_last_ip_set(ip_str);
    net_mgr_set_sta_connected(true, ip_str);
    net_ap_on_sta_connected(); /* close untouched fallback AP */
    net_mode_ctrl_ensure_web_mdns();
    atomic_store(&net_mode_state()->wifi_state, WIFI_CONN_STATE_CONNECTED);
    if (net_mode_is_ap_setup_active()) {
        /* APSTA: AP stays up; OLED still shows WEB setup is open. */
        net_mgr_notify_mode(NET_MODE_WEB_CFG, NET_AP_SETUP_IP);
    } else {
        sys_config_t cfg;
        net_mgr_get_config_copy(&cfg);
        net_mode_ctrl_notify_sta_mode(&cfg);
    }
    if (net_switch_cloud()) {
        net_mgr_notify_got_ip();
        sync_pipeline_trigger();
    }
}

void net_mode_ctrl_on_config_saved(const sys_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    /* cfg already persisted by net_mgr_save_config; switches sync from
     * sys_config_t (single source of truth). */
    net_switch_sync_from_config();
    net_mgr_notify_config_saved(cfg);
    net_ap_exit_after_save(); /* T-05-02: save success closes AP at once */
    if (cfg->wifi_ssid[0] != '\0' && cfg->wifi_enabled != 0U) {
        atomic_store(&net_mode_state()->sta_reconfig, true); /* reconnect STA with the new credentials */
        net_mode_ctrl_mark_dirty();
    }
}

void net_mode_ctrl_set_wifi_delayed(bool enabled, uint32_t delay_ms)
{
    s_delayed_wifi_target = enabled;
    s_delayed_wifi_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(delay_ms);
    s_delayed_wifi_pending = true;
}

bool net_mode_ctrl_is_ap_mode(void)
{
    return net_mode_is_ap_setup_active();
}

bool net_mode_ctrl_is_cloud_active(void)
{
    return net_switch_wifi() && net_switch_cloud() &&
           (atomic_load(&net_mode_state()->wifi_state) == WIFI_CONN_STATE_CONNECTED);
}

void net_mode_ctrl_on_wifi_switch(bool prev, bool enabled)
{
    (void)prev;
    if (!enabled) {
        net_ap_clear();
    }
    net_mode_ctrl_mark_dirty();
    net_mode_ctrl_refresh_state();
}

wifi_conn_state_t net_manager_get_wifi_state(void)
{
    return (wifi_conn_state_t)atomic_load(&net_mode_state()->wifi_state);
}

void net_mode_ctrl_on_cloud_switch(bool prev, bool enabled)
{
    if (!enabled) {
        net_manager_abort_voice_stream();
        sync_engine_lock_live();
    }
    if (prev != enabled && net_switch_wifi() &&
        atomic_load(&net_mode_state()->sta_link) == AP_STA_LINK_CONNECTED) {
        if (!net_mode_is_ap_setup_active()) {
            sys_config_t cfg;
            net_mgr_get_config_copy(&cfg);
            net_mode_ctrl_notify_sta_mode(&cfg);
        }
        if (enabled) {
            net_mgr_notify_got_ip();
            sync_pipeline_trigger();
        }
    }
}
