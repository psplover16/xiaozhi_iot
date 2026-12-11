/* 純函式音量增益與軟削波（無 ESP 相依，供 host 測試直接 include）。
 * 增益曲線 (pct/100)^2 Q15（感知近似）；軟削波門檻 0.75 FS 以下線性、
 * 以上以 tanh 平滑飽和逼近但不達滿幅，滿幅輸入約輸出 30816，避免爆音。 */
#ifndef AUDIO_VOLUME_CORE_H
#define AUDIO_VOLUME_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <math.h>

#define AUDIO_SOFT_CLIP_THRESHOLD 24576 /* 0.75 * 32768 */
#define AUDIO_SOFT_CLIP_HEADROOM  8191  /* 32767 - threshold */

static inline uint8_t audio_volume_clamp_pct(int32_t pct)
{
    if (pct < 0) return 0U;
    if (pct > 100) return 100U;
    return (uint8_t)pct;
}

static inline uint16_t audio_volume_gain_q15(uint8_t pct, bool muted)
{
    if (muted || pct == 0U) return 0U;
    uint32_t v = audio_volume_clamp_pct(pct);
    return (uint16_t)((v * v * 32768U) / 10000U);
}

static inline int16_t audio_soft_clip_sample(int32_t sample)
{
    int32_t mag = (sample < 0) ? -sample : sample;
    if (mag <= AUDIO_SOFT_CLIP_THRESHOLD) return (int16_t)sample;
    float over = (float)(mag - AUDIO_SOFT_CLIP_THRESHOLD) /
                 (float)AUDIO_SOFT_CLIP_HEADROOM;
    float sat = (float)AUDIO_SOFT_CLIP_THRESHOLD +
                (float)AUDIO_SOFT_CLIP_HEADROOM * tanhf(over);
    int32_t out = (int32_t)(sat + 0.5f);
    if (out > 32767) out = 32767;
    return (int16_t)((sample < 0) ? -out : out);
}

static inline void audio_volume_apply_gain(int16_t *samples, size_t count,
                                           uint16_t gain_q15)
{
    if (samples == NULL) return;
    if (gain_q15 == 0U) {
        for (size_t i = 0; i < count; i++) samples[i] = 0;
        return;
    }
    for (size_t i = 0; i < count; i++) {
        int32_t scaled = ((int32_t)samples[i] * (int32_t)gain_q15) >> 15;
        samples[i] = audio_soft_clip_sample(scaled);
    }
}

#endif /* AUDIO_VOLUME_CORE_H */
