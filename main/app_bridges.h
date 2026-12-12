#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "system_types.h"
#include "audio_engine.h"
#include "audio_busy_core.h"
#include "net_manager.h"
#include "sensor_hub.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * 儲存與補傳協調器介面（實作於 app_storage_sync.c）
 * ============================================================================ */
void      app_storage_init_bridge(void);
void      app_storage_on_sensor_record(const sensor_record_t *rec);
esp_err_t app_storage_on_offline_record(const sensor_record_t *rec, void *ctx);
void      app_storage_get_status(uint16_t *out_eeprom_cnt, bool *out_sd_mounted,
                                 uint32_t *out_sd_free_mb, void *ctx);
/* G-04 flush callback（符合 eeprom_overflow_flush_cb）：out_flushed 為
 * 已 SD 落盤驗證前綴筆數。實作於 app_storage_flush.c。 */
esp_err_t app_storage_eeprom_flush_to_sd(const sensor_record_t *records,
                                         size_t count, size_t *out_flushed);
uint32_t  app_storage_date_utc8(uint32_t unix_ts);
void      app_storage_refresh_alert_flags(uint8_t eeprom_flags);
void      app_storage_register_sync_sources(void);
void      app_storage_sd_reset(void);
esp_err_t app_storage_sd_peek_batch(sensor_record_t *out_buf, size_t max_count,
                                    size_t *out_count, void *ctx);
esp_err_t app_storage_sd_ack_batch(size_t count, void *ctx);
bool      app_storage_get_latest_snapshot(sensor_record_t *out_rec, env_stats_t *out_stats);

/* ============================================================================
 * 語音與命令協調器介面（實作於 app_media_voice.c）
 * ============================================================================ */
void      app_voice_on_audio_event(audio_event_t event, size_t pcm_bytes);
void      app_voice_on_command(voice_cmd_id_t cmd);
void      app_voice_on_tts_finished_gen(audio_tts_finish_t result,
                                        uint32_t gen);
bool      app_voice_play_beep(const uint8_t *wav, size_t len);
uint32_t  app_busy_claim(audio_busy_kind_t kind, bool preempt);
bool      app_busy_finish(uint32_t gen);
void      app_busy_stop(void);
audio_busy_kind_t app_busy_kind_reconciled(void);
esp_err_t app_voice_on_tts_ready(const uint8_t *audio_data, size_t audio_len,
                                 const char *content_type, void *ctx);
esp_err_t app_voice_on_play_file(const char *filepath, void *ctx);
bool      app_voice_is_audio_busy(void *ctx);
esp_err_t app_voice_get_sys_status(sys_status_snapshot_t *out_status, void *ctx);
void      app_voice_fill_audio_status(sys_status_snapshot_t *out_status);
esp_err_t app_voice_exec_ctrl_cmd(ctrl_cmd_id_t cmd, void *ctx);
/* G-08 (app_sgp41_warn.c) */
void      app_sgp41_warn_init(const sys_config_t *cfg);
void      app_sgp41_warn_apply_cfg(const sys_config_t *cfg);

#ifdef __cplusplus
}
#endif