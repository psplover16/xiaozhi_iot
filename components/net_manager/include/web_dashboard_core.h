#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-05-05/G-10: pure /api/status JSON assembly (host-testable).
 * Field sources (defined once here, gathered by web_dashboard.c):
 *   temp/humi  live cache SHT41   (null when sht41_valid=false)
 *   lux        live cache GY-30   (null when gy30_valid=false)
 *   voc/nox    live cache SGP41   (null when invalid or warming up;
 *              sgp41_warmup/sgp41_valid say which, never fake values)
 *   sgp41_warn G-08 hysteresis warning state
 *   ip/rssi    STA link (ip "" and rssi null when STA not connected)
 *   eeprom_*   EEPROM record count; pct = count*100/1024 capped 100
 *   sd_free_mb SD free space (0 + sd_mounted=false when unmounted)
 *   sync_pending EEPROM unsynced count
 * Dashboard polling must not reset the AP idle timeout (T-05-02);
 * the handler therefore never notes user activity. */

#define WEB_DASHBOARD_EEPROM_CAPACITY 1024U

typedef struct {
    bool     sht41_valid;
    float    temp_c;
    float    humi_pct;
    bool     gy30_valid;
    uint32_t lux;
    bool     sgp41_valid;
    bool     sgp41_warmup;
    bool     sgp41_warn;
    uint16_t voc_index;
    uint16_t nox_index;
    char     ip[20];      /* "" when STA has no IP */
    bool     rssi_valid;
    int      rssi;
    uint16_t eeprom_count;
    bool     sd_mounted;
    uint32_t sd_free_mb;
    uint16_t sync_pending;
    char     device_id[21]; /* G-06A readonly identity */
} web_dashboard_data_t;

static inline unsigned web_dashboard_eeprom_pct(uint16_t count)
{
    unsigned pct = ((unsigned)count * 100U) / WEB_DASHBOARD_EEPROM_CAPACITY;
    return pct > 100U ? 100U : pct;
}

/* Returns length written, or -1 if the buffer is too small. */
static inline int web_dashboard_build_json(const web_dashboard_data_t *d,
                                           char *out, size_t out_len)
{
    if (d == NULL || out == NULL || out_len == 0U) return -1;
    char temp[24], humi[24], lux[16], voc[16], nox[16], rssi[16];
    if (d->sht41_valid) {
        snprintf(temp, sizeof(temp), "%.1f", (double)d->temp_c);
        snprintf(humi, sizeof(humi), "%.1f", (double)d->humi_pct);
    } else {
        strcpy(temp, "null");
        strcpy(humi, "null");
    }
    if (d->gy30_valid) {
        snprintf(lux, sizeof(lux), "%lu", (unsigned long)d->lux);
    } else {
        strcpy(lux, "null");
    }
    if (d->sgp41_valid && !d->sgp41_warmup) {
        snprintf(voc, sizeof(voc), "%u", (unsigned)d->voc_index);
        snprintf(nox, sizeof(nox), "%u", (unsigned)d->nox_index);
    } else {
        strcpy(voc, "null");
        strcpy(nox, "null");
    }
    if (d->rssi_valid) {
        snprintf(rssi, sizeof(rssi), "%d", d->rssi);
    } else {
        strcpy(rssi, "null");
    }
    int n = snprintf(
        out, out_len,
        "{\"temp\":%s,\"humi\":%s,\"lux\":%s,\"voc\":%s,\"nox\":%s,"
        "\"sgp41_warn\":%s,\"sgp41_warmup\":%s,\"sgp41_valid\":%s,"
        "\"sht41_valid\":%s,\"gy30_valid\":%s,"
        "\"ip\":\"%s\",\"rssi\":%s,"
        "\"eeprom_pct\":%u,\"eeprom_count\":%u,"
        "\"sd_free_mb\":%lu,\"sd_mounted\":%s,\"sync_pending\":%u,"
        "\"device_id\":\"%s\"}",
        temp, humi, lux, voc, nox,
        d->sgp41_warn ? "true" : "false",
        d->sgp41_warmup ? "true" : "false",
        d->sgp41_valid ? "true" : "false",
        d->sht41_valid ? "true" : "false",
        d->gy30_valid ? "true" : "false",
        d->ip, rssi,
        web_dashboard_eeprom_pct(d->eeprom_count),
        (unsigned)d->eeprom_count,
        (unsigned long)d->sd_free_mb,
        d->sd_mounted ? "true" : "false",
        (unsigned)d->sync_pending, d->device_id);
    return (n < 0 || (size_t)n >= out_len) ? -1 : n;
}
#ifdef __cplusplus
}
#endif
