/**
 * @file net_hooks.c
 * @brief Zero-coupling hook registry and forwarding, split out of
 *        net_manager.c (>300 lines with G-09, G-11 spirit).
 */
#include "net_manager_priv.h"

#include <string.h>

static net_manager_hooks_t s_hooks = {0};

const net_manager_hooks_t *net_mgr_hooks(void)
{
    return &s_hooks;
}

void net_manager_register_hooks(const net_manager_hooks_t *hooks)
{
    if (hooks != NULL) {
        s_hooks = *hooks;
    } else {
        memset(&s_hooks, 0, sizeof(s_hooks));
    }
}

void net_mgr_query_storage_status(uint16_t *out_eeprom_cnt,
                                  bool *out_sd_mounted,
                                  uint32_t *out_sd_free_mb)
{
    if (s_hooks.get_storage_status != NULL) {
        s_hooks.get_storage_status(out_eeprom_cnt, out_sd_mounted,
                                   out_sd_free_mb, s_hooks.user_ctx);
    } else {
        *out_eeprom_cnt = 0;
        *out_sd_mounted = false;
        *out_sd_free_mb = 0;
    }
}

void net_mgr_notify_mode(net_mode_t mode, const char *info)
{
    if (s_hooks.on_mode_changed != NULL) {
        s_hooks.on_mode_changed(mode, info, s_hooks.user_ctx);
    }
}

void net_mgr_notify_got_ip(void)
{
    net_mgr_flag_got_ip();
}

void net_mgr_notify_config_saved(const sys_config_t *cfg)
{
    if (s_hooks.on_config_saved != NULL && cfg != NULL) {
        s_hooks.on_config_saved(cfg, s_hooks.user_ctx);
    }
}

void net_mgr_notify_play_file(const char *filepath)
{
    if (s_hooks.on_play_audio_file != NULL && filepath != NULL) {
        (void)s_hooks.on_play_audio_file(filepath, s_hooks.user_ctx);
    }
}

void net_mgr_notify_tts_ready(const uint8_t *data, size_t len,
                              const char *content_type)
{
    if (s_hooks.on_tts_audio_ready != NULL && data != NULL && len > 0U) {
        (void)s_hooks.on_tts_audio_ready(data, len, content_type, s_hooks.user_ctx);
    }
}

void net_mgr_notify_barge_in(void)
{
    if (s_hooks.on_barge_in != NULL) {
        s_hooks.on_barge_in(s_hooks.user_ctx);
    }
}

void net_mgr_request_factory_reset(void)
{
    if (s_hooks.on_factory_reset != NULL) {
        s_hooks.on_factory_reset(s_hooks.user_ctx); /* Unity test seam */
        return;
    }
    (void)net_mgr_factory_reset(); /* erase config + restart, no return */
}

bool net_mgr_is_audio_busy(void)
{
    if (s_hooks.is_audio_busy != NULL) {
        return s_hooks.is_audio_busy(s_hooks.user_ctx);
    }
    return false;
}

esp_err_t net_mgr_get_sys_status(sys_status_snapshot_t *out_status)
{
    if (out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_status, 0, sizeof(sys_status_snapshot_t));
    if (s_hooks.get_sys_status != NULL) {
        return s_hooks.get_sys_status(out_status, s_hooks.user_ctx);
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t net_mgr_exec_ctrl_cmd(ctrl_cmd_id_t cmd)
{
    if (s_hooks.exec_ctrl_cmd != NULL) {
        return s_hooks.exec_ctrl_cmd(cmd, s_hooks.user_ctx);
    }
    return ESP_ERR_NOT_SUPPORTED;
}


