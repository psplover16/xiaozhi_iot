/**
 * @file net_switch.c
 * @brief G-01: Wi-Fi/cloud switch runtime cache. Authoritative values live in
 *        sys_config_t (NVS, net_config_store.c); this file only caches them
 *        for atomic reads and debounce-persists changes back to sys_config_t.
 *        Split out of net_mode_ctrl.c (was >300 lines, G-11 spirit).
 */
#include "net_manager_priv.h"

#include <stdio.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "net_switch";
#define PERSIST_DEBOUNCE_MS 1000U

static atomic_bool s_wifi_en = true;
static atomic_bool s_cloud_en = true;
static atomic_bool s_persist_dirty = false;
static TickType_t  s_dirty_tick = 0;

bool net_switch_wifi(void)
{
    return atomic_load(&s_wifi_en);
}

bool net_switch_cloud(void)
{
    return atomic_load(&s_cloud_en);
}

void net_switch_sync_from_config(void)
{
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    atomic_store(&s_wifi_en, cfg.wifi_enabled != 0U);
    atomic_store(&s_cloud_en, cfg.cloud_enabled != 0U);
}

void net_switch_init_from_config(void)
{
    net_switch_sync_from_config();
    atomic_store(&s_persist_dirty, false);
}

static void mark_dirty(void)
{
    s_dirty_tick = xTaskGetTickCount();
    atomic_store(&s_persist_dirty, true);
}

void net_switch_persist_poll(void)
{
    if (!atomic_load(&s_persist_dirty)) {
        return;
    }
    if ((xTaskGetTickCount() - s_dirty_tick) < pdMS_TO_TICKS(PERSIST_DEBOUNCE_MS)) {
        return;
    }
    if (net_mgr_is_audio_busy()) {
        return;
    }
    atomic_store(&s_persist_dirty, false);
    esp_err_t err = net_mgr_update_switches(net_switch_wifi(), net_switch_cloud());
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Persist switches to sys_config failed: %s", esp_err_to_name(err));
        mark_dirty();
    }
}

esp_err_t net_manager_set_wifi_enabled(bool enabled)
{
    bool prev = atomic_exchange(&s_wifi_en, enabled);
    if (prev != enabled) {
        mark_dirty();
    }
    net_mode_ctrl_on_wifi_switch(prev, enabled);
    return ESP_OK;
}

bool net_manager_is_wifi_enabled(void)
{
    return net_switch_wifi();
}

void net_manager_set_cloud_enabled(bool enabled)
{
    bool prev = atomic_exchange(&s_cloud_en, enabled);
    if (prev != enabled) {
        mark_dirty();
    }
    net_mode_ctrl_on_cloud_switch(prev, enabled);
}

bool net_manager_is_cloud_enabled(void)
{
    return net_switch_cloud();
}

void net_manager_format_ip_display(const char *ip_str, bool cloud_en,
                                   char *out_buf, size_t out_len)
{
    if (out_buf == NULL || out_len == 0U) {
        return;
    }
    const char *ip = (ip_str != NULL && ip_str[0] != '\0') ? ip_str : "0.0.0.0";
    if (cloud_en) {
        snprintf(out_buf, out_len, "%s", ip);
    } else {
        snprintf(out_buf, out_len, "%s [LAN]", ip);
    }
}

esp_err_t net_mode_ctrl_set_legacy_mode(net_mode_t mode)
{
    if (mode > NET_MODE_WEB_CFG) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode == NET_MODE_OFFLINE) {
        return net_manager_set_wifi_enabled(false);
    }
    if (mode == NET_MODE_ONLINE) {
        net_manager_set_cloud_enabled(true);
        (void)net_mode_exit_ap_setup(); /* STA kept if already connected */
        return net_manager_set_wifi_enabled(true);
    }
    net_mode_ctrl_force_ap_setup();
    return ESP_OK;
}

net_mode_t net_mode_ctrl_get_legacy_mode(void)
{
    if (!net_switch_wifi() || net_manager_get_wifi_state() == WIFI_CONN_STATE_OFF) {
        return NET_MODE_OFFLINE;
    }
    if (net_mode_ctrl_is_ap_mode() || !net_switch_cloud()) {
        return NET_MODE_WEB_CFG;
    }
    return NET_MODE_ONLINE;
}
