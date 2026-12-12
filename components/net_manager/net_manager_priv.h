#pragma once

#include "net_manager.h"
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

/* net_manager.c 內部共享狀態與 Hook 轉發介面 */
void      net_mgr_get_config_copy(sys_config_t *out_cfg);
esp_err_t net_mgr_save_config(const sys_config_t *new_cfg);
/* Config RMW transaction: copy -> mutator -> sanitize -> NVS -> RAM
 * all under the config mutex, so concurrent web save / switch /
 * volume updates cannot lose each other's fields or leave RAM != NVS.
 * Mutator runs under the lock: it must not call get_config_copy /
 * save_config / update_config. out_saved (nullable) gets the saved
 * sanitized config for on_config_saved apply. */
typedef esp_err_t (*net_cfg_mutator_t)(sys_config_t *candidate, void *ctx);
esp_err_t net_mgr_update_config(net_cfg_mutator_t mutator, void *ctx,
                                sys_config_t *out_saved);
void      net_config_store_init(void);
esp_err_t net_mgr_update_switches(bool wifi_enabled, bool cloud_enabled);
void      net_switch_init_from_config(void);
void      net_switch_sync_from_config(void);
void      net_switch_persist_poll(void);
bool      net_switch_wifi(void);
bool      net_switch_cloud(void);
void      net_mode_ctrl_on_wifi_switch(bool prev, bool enabled);
void      net_mode_ctrl_on_cloud_switch(bool prev, bool enabled);
bool      net_mgr_is_sta_connected(void);
void      net_mgr_set_sta_connected(bool connected, const char *ip_str);
void      net_mgr_query_storage_status(uint16_t *out_eeprom_cnt,
                                       bool *out_sd_mounted,
                                       uint32_t *out_sd_free_mb);
void      net_mgr_notify_mode(net_mode_t mode, const char *info);
void      net_mgr_notify_got_ip(void);
void      net_mgr_notify_config_saved(const sys_config_t *cfg);
void      net_mgr_notify_play_file(const char *filepath);
void      net_mgr_notify_tts_ready(const uint8_t *data, size_t len,
                                   const char *content_type);
bool      net_mgr_is_audio_busy(void);
esp_err_t net_mgr_get_sys_status(sys_status_snapshot_t *out_status);
esp_err_t net_mgr_exec_ctrl_cmd(ctrl_cmd_id_t cmd);
void      sync_pipeline_poll(bool cloud_active,
                              sync_upload_batch_fn upload_fn, int64_t now_ms);
esp_err_t net_mgr_http_upload_batch(const sensor_record_t *batch, size_t count,
                                    size_t *out_accepted);

/* Shared Wi-Fi transition state (net_wifi_apply.c owns the instance).
 * Written from the Wi-Fi event task, net task, httpd and button
 * contexts: every scalar is atomic; last_ip is spinlock-guarded and
 * only touched through the copy helpers below (no torn reads). */
typedef struct {
    atomic_int    wifi_state;
    atomic_bool   wifi_dirty;
    atomic_bool   mdns_started;
    atomic_bool   wifi_started;
    atomic_bool   sta_reconfig;
    atomic_int    sta_link; /* ap_sta_link_t */
    atomic_int    sta_retry_cnt;
    atomic_int    suppress_disconnect;
    char          last_ip[20]; /* spinlock-guarded, helpers only */
} net_mode_state_t;
net_mode_state_t *net_mode_state(void);
void net_mode_last_ip_set(const char *ip);
void net_mode_last_ip_clear(void);
void net_mode_last_ip_copy(char *out, size_t out_len);
/* Transition failure retry (backoff, wifi_retry_core.h): schedule a
 * re-apply; poll fires it when due; success/explicit request resets. */
void net_wifi_retry_schedule(const char *what, esp_err_t err);
void net_wifi_retry_poll(void);
void net_wifi_retry_reset(void);
void net_mode_ctrl_apply_transition(void);
void net_mode_ctrl_ensure_web_mdns(void);
void net_mode_ctrl_notify_sta_mode(const sys_config_t *cfg);

/* net_mode_ctrl.c / net_switch.c 開關狀態機（權威值在 sys_config_t）與 mDNS 介面 */
void       net_mode_ctrl_init(bool boot_btn_pressed);
void       net_mode_ctrl_poll(void);
void       net_button_init(bool boot_pressed);
void       net_mode_ctrl_force_ap_setup(void);
void       net_mode_ctrl_on_sta_start(void);
void       net_mode_ctrl_on_sta_disconnected(void);
void       net_mode_ctrl_on_got_ip(const char *ip_str);
void       net_mode_ctrl_on_config_saved(const sys_config_t *cfg);
void       net_mode_ctrl_set_wifi_delayed(bool enabled, uint32_t delay_ms);
bool       net_mode_ctrl_is_ap_mode(void);
void       net_mode_ctrl_mark_dirty(void);
void       net_mode_ctrl_refresh_state(void);
bool       net_ap_wanted(bool has_ssid);
bool       net_ap_is_running(void);
void       net_ap_set_running(bool running);
void       net_ap_clear(void);
esp_err_t  net_ap_enter(bool first_setup);
bool       net_ap_is_first_setup(void);
esp_err_t  net_ap_enter_fallback(void);
void       net_ap_on_sta_connected(void);
void       net_ap_note_user_activity(void);
void       net_ap_exit_after_save(void);
void       net_ap_poll(void);
void       net_mgr_notify_barge_in(void);
void       net_mgr_request_factory_reset(void);
esp_err_t  net_mgr_factory_reset(void);
const net_manager_hooks_t *net_mgr_hooks(void);
void       net_mgr_flag_got_ip(void);
bool       net_mode_ctrl_is_cloud_active(void);
esp_err_t  net_mode_ctrl_set_legacy_mode(net_mode_t mode);
net_mode_t net_mode_ctrl_get_legacy_mode(void);

/* web_config.c HTTP 伺服器生命週期介面 */
esp_err_t web_config_httpd_start(void);
esp_err_t web_config_start(const sys_config_t *cfg);
void      web_config_stop(void);

/* voice_cloud.c 雲端語音任務初始化 */
esp_err_t voice_cloud_init(void);

#ifdef __cplusplus
}
#endif