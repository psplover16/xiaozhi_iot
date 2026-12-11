/* Pre-roll 環形緩衝純邏輯（無 ESP 相依，供 host 測試直接 include）。
 * 呼叫端提供緩衝（裝置端為 PSRAM）；push 覆寫最舊，extract 依時間序
 * 一次性導出並清空，供喚醒時拼接在辨識流最前段（T-03-04）。 */
#ifndef AUDIO_PREROLL_CORE_H
#define AUDIO_PREROLL_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AUDIO_PREROLL_SAMPLE_RATE_HZ 16000U
#define AUDIO_PREROLL_DEFAULT_MS     500U

typedef struct {
    int16_t *buf;
    size_t   cap;   /* 容量（samples） */
    size_t   head;  /* 最舊 sample 索引 */
    size_t   count; /* 有效 samples，<= cap */
} audio_preroll_core_t;

static inline size_t audio_preroll_samples_for_ms(uint32_t duration_ms)
{
    return (size_t)(((uint64_t)duration_ms * AUDIO_PREROLL_SAMPLE_RATE_HZ) / 1000U);
}

static inline void audio_preroll_core_init(audio_preroll_core_t *core,
                                           int16_t *buf, size_t cap)
{
    if (core == NULL) return;
    core->buf = buf;
    core->cap = (buf != NULL) ? cap : 0U;
    core->head = 0U;
    core->count = 0U;
}

static inline void audio_preroll_core_clear(audio_preroll_core_t *core)
{
    if (core == NULL) return;
    core->head = 0U;
    core->count = 0U;
}

static inline void audio_preroll_core_push(audio_preroll_core_t *core,
                                           const int16_t *samples, size_t count)
{
    if (core == NULL || core->buf == NULL || core->cap == 0U ||
        samples == NULL || count == 0U) return;
    if (count >= core->cap) { /* 只保留最新 cap 筆 */
        samples += count - core->cap;
        count = core->cap;
        core->head = 0U;
        core->count = 0U;
    }
    size_t write_pos = (core->head + core->count) % core->cap;
    size_t first = core->cap - write_pos;
    if (first > count) first = count;
    memcpy(&core->buf[write_pos], samples, first * sizeof(int16_t));
    if (count > first)
        memcpy(&core->buf[0], samples + first, (count - first) * sizeof(int16_t));
    size_t overflow = (core->count + count > core->cap)
                          ? (core->count + count - core->cap) : 0U;
    core->head = (core->head + overflow) % core->cap;
    core->count += count - overflow;
}

/* 依時間序（最舊→最新）複製至 out 並清空；回傳實際導出 samples。 */
static inline size_t audio_preroll_core_extract(audio_preroll_core_t *core,
                                                int16_t *out, size_t max_count)
{
    if (core == NULL || core->buf == NULL || out == NULL || max_count == 0U)
        return 0U;
    size_t n = (core->count < max_count) ? core->count : max_count;
    /* max_count < count 時保留最新 n 筆（喚醒拼接要的是緊鄰開口段） */
    size_t start = (core->head + (core->count - n)) % core->cap;
    size_t first = core->cap - start;
    if (first > n) first = n;
    memcpy(out, &core->buf[start], first * sizeof(int16_t));
    if (n > first)
        memcpy(out + first, &core->buf[0], (n - first) * sizeof(int16_t));
    audio_preroll_core_clear(core);
    return n;
}

#endif /* AUDIO_PREROLL_CORE_H */
