#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "system_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*sensor_new_record_cb)(const sensor_record_t *rec);

esp_err_t sensor_hub_init(sensor_new_record_cb on_record_cb);
/* G-02 開機接續：main 掃描 EEPROM/SD 未同步紀錄後呼叫（watermark 可為 NULL=遺失保守未同步） */
void      sensor_hub_seq_observe(const sensor_record_t *rec);
void      sensor_hub_seq_init_from_scan(const sensor_record_t *recs, size_t count,
                                        const synced_watermark_t *wm);
esp_err_t sensor_hub_start_task(void); // T-01-05: Core 0, prio 5, 1s tick
void      sensor_hub_set_intervals(uint16_t sht41_sec, uint16_t gy30_sec, uint16_t log_sec);
esp_err_t sensor_hub_get_live_cache(sensor_live_cache_t *out_cache);
esp_err_t sensor_hub_build_record_snapshot(sensor_record_t *out_rec);
esp_err_t sensor_hub_sync_ntp(void);   // Mode 1 聯網後透過 esp_sntp.h 校準 DS3231
uint32_t  sensor_hub_get_date_yyyymmdd(uint32_t unix_ts);

#ifdef __cplusplus
}
#endif
