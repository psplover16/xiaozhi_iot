/**
 * @file seq_record.c
 * @brief G-02: seq_id/seq_epoch allocation, boot continuation scan,
 *        synced-watermark judgement and sensor_record CRC32 helpers.
 *        Pure logic (only esp_rom_crc dependency) for host testing.
 *        CRC-failed records are skipped during scan (never trusted for
 *        seq continuation, never deleted here; repair is T-02-04).
 */
#include <string.h>
#include "esp_rom_crc.h"
static uint32_t crc32_of(const uint8_t *d, size_t n){ return esp_rom_crc32_le(0U,d,(uint32_t)n); }
#include "system_types.h"

void sensor_record_set_epoch(sensor_record_t *rec, uint32_t epoch)
{
    if (rec == NULL) return;
    rec->reserved[0] = (uint8_t)(epoch & 0xFFU);
    rec->reserved[1] = (uint8_t)((epoch >> 8) & 0xFFU);
    rec->reserved[2] = (uint8_t)((epoch >> 16) & 0xFFU);
    rec->reserved[3] = (uint8_t)((epoch >> 24) & 0xFFU);
    rec->reserved[4] = 0U;
    rec->reserved[5] = 0U;
}

uint32_t sensor_record_get_epoch(const sensor_record_t *rec)
{
    if (rec == NULL) return 0U;
    return (uint32_t)rec->reserved[0] | ((uint32_t)rec->reserved[1] << 8) |
           ((uint32_t)rec->reserved[2] << 16) | ((uint32_t)rec->reserved[3] << 24);
}

void sensor_record_finalize_crc32(sensor_record_t *rec)
{
    if (rec == NULL) return;
    rec->crc32 = crc32_of((const uint8_t *)rec,
                                  offsetof(sensor_record_t, crc32));
}

bool sensor_record_crc32_valid(const sensor_record_t *rec)
{
    if (rec == NULL) return false;
    /* Blank EEPROM (all 0xFF) / zeroed record must not pass by accident. */
    bool all_ff = true, all_00 = true;
    const uint8_t *b = (const uint8_t *)rec;
    for (size_t i = 0; i < sizeof(*rec); i++) {
        if (b[i] != 0xFFU) all_ff = false;
        if (b[i] != 0x00U) all_00 = false;
    }
    if (all_ff || all_00) return false;
    return rec->crc32 == crc32_of(b, offsetof(sensor_record_t, crc32));
}

int seq_compare(uint32_t epoch_a, uint16_t seq_a, uint32_t epoch_b, uint16_t seq_b)
{
    if (epoch_a != epoch_b) return (epoch_a > epoch_b) ? 1 : -1;
    if (seq_a != seq_b) return (seq_a > seq_b) ? 1 : -1;
    return 0;
}

static bool watermark_max(const synced_watermark_t *wm, uint32_t *e, uint16_t *s);
static void set_next_after(seq_state_t *st, uint32_t epoch, uint16_t seq)
{
    if (seq == 0xFFFFU) {
        st->seq_epoch = epoch + 1U;
        st->next_seq = 0U;
    } else {
        st->seq_epoch = epoch;
        st->next_seq = (uint16_t)(seq + 1U);
    }
    st->initialized = true;
}

bool seq_state_allocate(seq_state_t *st, uint32_t *out_epoch, uint16_t *out_seq)
{
    if (st == NULL || out_epoch == NULL || out_seq == NULL) return false;
    if (!st->initialized) {
        st->seq_epoch = 0U;
        st->next_seq = 0U;
        st->initialized = true;
    }
    *out_epoch = st->seq_epoch;
    *out_seq = st->next_seq;
    set_next_after(st, st->seq_epoch, st->next_seq);
    return true;
}

void seq_state_init_from_scan(seq_state_t *st, const sensor_record_t *recs,
                              size_t count, const synced_watermark_t *wm,
                              size_t *out_skipped_crc)
{
    if (st == NULL) return;
    size_t skipped = 0;
    bool found = false;
    uint32_t best_epoch = 0;
    uint16_t best_seq = 0;
    if (recs != NULL) {
        for (size_t i = 0; i < count; i++) {
            if (!sensor_record_crc32_valid(&recs[i])) {
                skipped++;
                continue; /* CRC 失敗：跳過，不信任、不刪除 */
            }
            uint32_t e = sensor_record_get_epoch(&recs[i]);
            if (!found || seq_compare(e, recs[i].seq_id, best_epoch, best_seq) > 0) {
                found = true;
                best_epoch = e;
                best_seq = recs[i].seq_id;
            }
        }
    }
    if (out_skipped_crc != NULL) *out_skipped_crc = skipped;
    if (found) {
        /* 若 watermark 比掃描結果更新（資料已轉存/同步清空），以 watermark 為準避免重用 seq */
        if (wm != NULL && wm->valid) {
            uint32_t we; uint16_t ws;
            if (watermark_max(wm, &we, &ws) &&
                seq_compare(we, ws, best_epoch, best_seq) > 0) {
                set_next_after(st, we, ws);
                return;
            }
        }
        set_next_after(st, best_epoch, best_seq);
        return;
    }
    if (wm != NULL && wm->valid) {
        uint32_t we; uint16_t ws;
        if (watermark_max(wm, &we, &ws)) {
            set_next_after(st, we, ws);
            return;
        }
    }
    /* 全空/全損壞/watermark 遺失：epoch=0,next=0；既有紀錄保守視為未同步 */
    st->seq_epoch = 0U;
    st->next_seq = 0U;
    st->initialized = true;
}

/* watermark 兩欄位各有 epoch；舊資料 synced/flushed_valid 未設時以 valid 為準。 */
static bool watermark_max(const synced_watermark_t *wm, uint32_t *e, uint16_t *s)
{
    bool have = false;
    if (wm->synced_valid || (wm->valid && !wm->flushed_valid)) {
        *e = wm->synced_epoch; *s = wm->last_synced_seq; have = true;
    }
    if (wm->flushed_valid &&
        (!have || seq_compare(wm->flushed_epoch, wm->last_flushed_seq, *e, *s) > 0)) {
        *e = wm->flushed_epoch; *s = wm->last_flushed_seq; have = true;
    }
    return have;
}

bool seq_record_is_synced(const sensor_record_t *rec, const synced_watermark_t *wm)
{
    if (rec == NULL || wm == NULL || !wm->valid) return false;
    if (!wm->synced_valid && wm->flushed_valid) return false;
    return seq_compare(sensor_record_get_epoch(rec), rec->seq_id,
                       wm->synced_epoch, wm->last_synced_seq) <= 0;
}

/* 已處理 = 已 ACK 或已 SD 落盤；只有此類 slot 可被回收覆寫（G-03）。 */
bool seq_record_is_processed(const sensor_record_t *rec, const synced_watermark_t *wm)
{
    if (rec == NULL || wm == NULL || !wm->valid) return false;
    uint32_t e = sensor_record_get_epoch(rec);
    if ((wm->synced_valid || !wm->flushed_valid) &&
        seq_compare(e, rec->seq_id, wm->synced_epoch, wm->last_synced_seq) <= 0)
        return true;
    return wm->flushed_valid &&
           seq_compare(e, rec->seq_id, wm->flushed_epoch, wm->last_flushed_seq) <= 0;
}

void seq_state_observe_record(seq_state_t *st, const sensor_record_t *rec)
{
    if (st == NULL || !sensor_record_crc32_valid(rec)) return;
    uint32_t e = sensor_record_get_epoch(rec);
    if (!st->initialized) { set_next_after(st, e, rec->seq_id); return; }
    /* next 指向待配發值；僅當紀錄 >= next 對應的上一筆時推進 */
    uint32_t cur_epoch = st->seq_epoch;
    uint16_t cur_seq = st->next_seq;
    /* 將 next 換算為「已用最大值」比較：next=0 表示上一筆為 (epoch-1,65535) */
    uint32_t used_epoch = (cur_seq == 0U && cur_epoch > 0U) ? cur_epoch - 1U : cur_epoch;
    uint16_t used_seq = (cur_seq == 0U) ? 0xFFFFU : (uint16_t)(cur_seq - 1U);
    if (seq_compare(e, rec->seq_id, used_epoch, used_seq) > 0) {
        set_next_after(st, e, rec->seq_id);
    }
}
