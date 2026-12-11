#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "system_types.h"
#include "sensor_snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file sensor_hub_core.h
 * @brief T-01-07 testable core of the T-01-05 sampling hub.
 *
 * Pure logic, no FreeRTOS / driver calls: schedule decisions,
 * per-channel result application (validity flags, peak noting,
 * warmup) and SGP41 compensation-input selection. sensor_hub.c
 * drives the real sensors with these primitives (driver reads
 * outside cache_mutex, apply_* under it); unit tests inject mock
 * drivers through sensor_hub_core_tick() instead.
 *
 * Cadence (Lin decision): SGP41 fixed every 1 s tick regardless of
 * config; SHT41 / GY-30 / archive log follow their configured
 * intervals. Tick 0 samples SHT41+SGP41+GY-30 immediately; the log
 * is due after log_sec ticks have elapsed.
 */

#define SENSOR_HUB_SGP41_WARMUP_SEC 45U

typedef enum {
    SENSOR_HUB_DUE_SHT41 = (1U << 0),
    SENSOR_HUB_DUE_SGP41 = (1U << 1), /* always due: fixed 1 s */
    SENSOR_HUB_DUE_GY30  = (1U << 2),
    SENSOR_HUB_DUE_LOG   = (1U << 3),
} sensor_hub_due_t;

/* Mockable driver injection. read_sgp41 receives the compensation
 * temperature/humidity chosen from the latest valid SHT41 sample
 * (or SGP41 defaults when SHT41 is invalid). Return false on
 * sensor failure; outputs are then ignored. */
typedef struct {
    bool (*read_sht41)(void *ctx, float *out_temp, float *out_humi);
    bool (*read_gy30)(void *ctx, uint16_t *out_lux);
    bool (*read_sgp41)(void *ctx, float comp_temp_c, float comp_humi_rh,
                       int32_t *out_voc, int32_t *out_nox);
    void *ctx;
} sensor_hub_drivers_t;

typedef struct {
    sensor_live_cache_t cache;      /* cache_mutex unused by core */
    sensor_snapshot_state_t snap;   /* peaks + G-02 seq state */
    uint16_t sht_sec, gy_sec, log_sec;
    uint32_t tick;                  /* next 1 s tick index */
    uint32_t sgp_ticks;             /* SGP41 samples attempted */
} sensor_hub_core_t;

/* Zero intervals fall back to SYS_CONFIG_DEFAULT_*; cache starts
 * with VOC/NOx INVALID and no valid flags. Seq state is left
 * uninitialized so boot continuation can seed it. */
void sensor_hub_core_init(sensor_hub_core_t *core, uint16_t sht_sec,
                          uint16_t gy_sec, uint16_t log_sec);
void sensor_hub_core_set_intervals(sensor_hub_core_t *core, uint16_t sht_sec,
                                   uint16_t gy_sec, uint16_t log_sec);

/* Pure schedule decision for one 1 s tick index. */
uint32_t sensor_hub_schedule(uint32_t tick, uint16_t sht_sec,
                             uint16_t gy_sec, uint16_t log_sec);

/* Compensation inputs for the next SGP41 sample: latest valid
 * SHT41 values, else SGP41_DEFAULT_COMP_* (25 C / 50 %RH). */
void sensor_hub_core_compensation(const sensor_hub_core_t *core,
                                  float *out_temp_c, float *out_humi_rh);

/* Apply one channel result. Failure keeps the last value and
 * clears only that channel's valid flag. apply_sgp41 counts the
 * attempt toward warmup, clamps indices to 0..500, notes the
 * window peak only for valid post-warmup samples, and mirrors
 * peaks into the live cache. */
void sensor_hub_core_apply_sht41(sensor_hub_core_t *core, bool ok,
                                 float temp_c, float humi_rh, uint32_t now);
void sensor_hub_core_apply_gy30(sensor_hub_core_t *core, bool ok,
                                uint16_t lux, uint32_t now);
void sensor_hub_core_apply_sgp41(sensor_hub_core_t *core, bool ok,
                                 int32_t voc, int32_t nox, uint32_t now);

/* One 1 s tick with injected drivers, in hub order
 * SHT41 -> SGP41 (fresh compensation) -> GY-30. Single-threaded
 * composition for tests; returns the due mask, SENSOR_HUB_DUE_LOG
 * set when an archive snapshot is due after this tick. */
uint32_t sensor_hub_core_tick(sensor_hub_core_t *core,
                              const sensor_hub_drivers_t *drv, uint32_t now);

/* Archive snapshot via sensor_snapshot_build + peak mirror.
 * Caller serializes against apply_* (hub holds cache_mutex). */
bool sensor_hub_core_build_record(sensor_hub_core_t *core, uint32_t timestamp,
                                  bool rtc_synced, sensor_record_t *out);

#ifdef __cplusplus
}
#endif
