/* 純函式 PCM 格式轉換（無 ESP 相依，供 host 測試直接 include）。
 * INMP441 經 I2S 32-bit stereo slot 輸入：有效資料在高 16 位，
 * 抽取方式固定為算術右移 16 位得 int16；雙麥 fallback 取 L/R 平均。 */
#ifndef AUDIO_PCM_FORMAT_H
#define AUDIO_PCM_FORMAT_H

#include <stdint.h>

static inline int16_t audio_pcm_extract_inmp441(int32_t raw32)
{
    return (int16_t)(raw32 >> 16);
}

static inline int16_t audio_pcm_mix_mono(int16_t left, int16_t right)
{
    return (int16_t)(((int32_t)left + (int32_t)right) >> 1);
}

#endif /* AUDIO_PCM_FORMAT_H */
