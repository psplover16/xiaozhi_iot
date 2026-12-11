/* T-03-06 錄音純邏輯（無 ESP 相依，供 host 測試）：44B WAV header、
 * 固定路徑檔名（同秒序號避碰撞）、上限換算、自動停止判定、byte ring。 */
#ifndef LOCAL_RECORDER_CORE_H
#define LOCAL_RECORDER_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "local_recorder.h"

#define LOCAL_REC_SAMPLE_RATE_HZ 16000U
#define LOCAL_REC_CHANNELS       1U
#define LOCAL_REC_BITS           16U
#define LOCAL_REC_BYTES_PER_SEC  (LOCAL_REC_SAMPLE_RATE_HZ * 2U)
#define LOCAL_REC_WAV_HEADER_LEN 44U
#define LOCAL_REC_MIN_MINUTES    1U
#define LOCAL_REC_MAX_MINUTES    120U
#define LOCAL_REC_DEFAULT_MINUTES 10U

static inline uint16_t local_rec_clamp_minutes(uint16_t minutes)
{
    if (minutes < LOCAL_REC_MIN_MINUTES) return LOCAL_REC_MIN_MINUTES;
    if (minutes > LOCAL_REC_MAX_MINUTES) return LOCAL_REC_MAX_MINUTES;
    return minutes;
}

static inline uint32_t local_rec_max_data_bytes(uint16_t minutes)
{
    return (uint32_t)local_rec_clamp_minutes(minutes) * 60U *
           LOCAL_REC_BYTES_PER_SEC;
}

static inline void local_rec_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline void local_rec_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* 標準 PCM WAV header；data_bytes=0 為錄音開始時的虛擬 header，
 * 停止時以真實長度重寫同一 44B。 */
static inline void local_rec_wav_header(uint8_t out[LOCAL_REC_WAV_HEADER_LEN],
                                        uint32_t data_bytes)
{
    if (out == NULL) return;
    memcpy(out + 0, "RIFF", 4);
    local_rec_put_u32(out + 4, 36U + data_bytes);
    memcpy(out + 8, "WAVE", 4);
    memcpy(out + 12, "fmt ", 4);
    local_rec_put_u32(out + 16, 16U); /* fmt chunk size */
    local_rec_put_u16(out + 20, 1U);  /* PCM */
    local_rec_put_u16(out + 22, (uint16_t)LOCAL_REC_CHANNELS);
    local_rec_put_u32(out + 24, LOCAL_REC_SAMPLE_RATE_HZ);
    local_rec_put_u32(out + 28, LOCAL_REC_BYTES_PER_SEC); /* byte rate */
    local_rec_put_u16(out + 32, 2U);                      /* block align */
    local_rec_put_u16(out + 34, (uint16_t)LOCAL_REC_BITS);
    memcpy(out + 36, "data", 4);
    local_rec_put_u32(out + 40, data_bytes);
}

/* seq<=1: YYYYMMDD_HHMMSS.wav；seq>=2: ..._2.wav（同秒避碰撞）。 */
static inline bool local_rec_format_path(char *out, size_t out_size,
                                         int year, int month, int day,
                                         int hour, int minute, int second,
                                         unsigned seq)
{
    if (out == NULL || out_size == 0U) return false;
    if (year < 1970 || year > 9999 || month < 1 || month > 12 ||
        day < 1 || day > 31 || hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || second < 0 || second > 60)
        return false;
    int n;
    if (seq <= 1U) {
        n = snprintf(out, out_size, "%s/%04d%02d%02d_%02d%02d%02d.wav",
                     LOCAL_RECORDER_DIR, year, month, day, hour, minute,
                     second);
    } else {
        n = snprintf(out, out_size, "%s/%04d%02d%02d_%02d%02d%02d_%u.wav",
                     LOCAL_RECORDER_DIR, year, month, day, hour, minute,
                     second, seq);
    }
    return n > 0 && (size_t)n < out_size;
}

/* 自動停止判定：寫入失敗優先，其次上限、空間（free_mb==0 視為不足；
 * 查詢失敗由呼叫端傳入非零避免誤停，寫入 ENOSPC 仍會兜底）。 */
static inline local_recorder_stop_reason_t local_rec_stop_decision(
    uint32_t data_bytes, uint32_t max_bytes, uint32_t free_mb,
    bool write_failed, bool write_enospc)
{
    if (write_failed)
        return write_enospc ? LOCAL_REC_STOP_SD_FULL
                            : LOCAL_REC_STOP_WRITE_ERROR;
    if (max_bytes > 0U && data_bytes >= max_bytes)
        return LOCAL_REC_STOP_MAX_DURATION;
    if (free_mb == 0U) return LOCAL_REC_STOP_SD_FULL;
    return LOCAL_REC_STOP_NONE;
}

/* PSRAM 中繼 byte ring（呼叫端提供緩衝）：push 回傳實際接受 bytes，
 * 不足即溢位（呼叫端據此安全停止，絕不阻塞音訊任務）。 */
typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   head;
    size_t   count;
} local_rec_ring_t;

static inline void local_rec_ring_init(local_rec_ring_t *ring, uint8_t *buf,
                                       size_t cap)
{
    if (ring == NULL) return;
    ring->buf = buf;
    ring->cap = (buf != NULL) ? cap : 0U;
    ring->head = 0U;
    ring->count = 0U;
}

static inline size_t local_rec_ring_push(local_rec_ring_t *ring,
                                         const uint8_t *data, size_t len)
{
    if (ring == NULL || ring->buf == NULL || data == NULL) return 0U;
    size_t space = ring->cap - ring->count;
    size_t n = (len < space) ? len : space;
    size_t write_pos = (ring->head + ring->count) % ring->cap;
    size_t first = ring->cap - write_pos;
    if (first > n) first = n;
    memcpy(&ring->buf[write_pos], data, first);
    if (n > first) memcpy(&ring->buf[0], data + first, n - first);
    ring->count += n;
    return n;
}

static inline size_t local_rec_ring_pop(local_rec_ring_t *ring, uint8_t *out,
                                        size_t max_len)
{
    if (ring == NULL || ring->buf == NULL || out == NULL) return 0U;
    size_t n = (ring->count < max_len) ? ring->count : max_len;
    if (n == 0U) return 0U;
    size_t first = ring->cap - ring->head;
    if (first > n) first = n;
    memcpy(out, &ring->buf[ring->head], first);
    if (n > first) memcpy(out + first, &ring->buf[0], n - first);
    ring->head = (ring->head + n) % ring->cap;
    ring->count -= n;
    return n;
}

#endif /* LOCAL_RECORDER_CORE_H */
