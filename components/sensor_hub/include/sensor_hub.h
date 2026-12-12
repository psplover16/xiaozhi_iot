#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "system_types.h"
#include "sgp41_warn.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*sensor_new_record_cb)(const sensor_record_t *rec);

esp_err_t sensor_hub_init(sensor_new_record_cb on_record_cb);
/* G-02 開機接續：main 掃描 EEPROM/SD 未同步紀錄後呼叫（watermark 可為 NULL=遺失保守未同步） */
void      sensor_hub_seq_observe(const sensor_record_t *rec);
void      sensor_hub_seq_init_from_scan(const sensor_record_t *recs, size_t count,
                                        const synced_watermark_t *wm);
/* 掃描完成後呼叫：跳過上次開機預留區塊尾端並預留新區塊（NVS
 * high-water，防已同步回收後重開機重用 seq；不動 watermark）。 */
void      sensor_hub_seq_reserve_boot(void);
esp_err_t sensor_hub_start_task(void); // T-01-05: Core 0, prio 5, 1s tick
void      sensor_hub_set_intervals(uint16_t sht41_sec, uint16_t gy30_sec, uint16_t log_sec);
esp_err_t sensor_hub_get_live_cache(sensor_live_cache_t *out_cache);
esp_err_t sensor_hub_build_record_snapshot(sensor_record_t *out_rec);
esp_err_t sensor_hub_rtc_writeback(void); /* T-06-03: SNTP 校時後回寫 DS3231（本地時間） */
uint32_t  sensor_hub_get_date_yyyymmdd(uint32_t unix_ts);
/* G-08: warning evaluated every 1 s tick; cb gets display state +
 * beep_due. audio_busy is queried via the registered busy hook so
 * beeps defer during TTS/music/recording/barge-in. */
/* Return true only if a due beep actually played (commit gate). */
typedef bool (*sensor_warn_cb)(bool warning, bool beep_due);
typedef bool (*sensor_audio_busy_cb)(void);
void sensor_hub_register_warn_cb(sensor_warn_cb cb, sensor_audio_busy_cb busy);
void sensor_hub_set_warn_cfg(const sgp41_warn_cfg_t *cfg);
/* T-05-05: current G-08 warning display state for the dashboard. */
bool sensor_hub_is_sgp41_warning(void);

#ifdef __cplusplus
}
#endif
