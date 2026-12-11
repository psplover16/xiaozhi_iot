/* G-07 TTS content-type 分派純邏輯（無 ESP 相依，供 host 測試）。
 * G-06A 未定案前先以此定義契約：僅接受 WAV/MP3 mime，未知/缺失 type
 * 明確拒絕（不得假設 audio/mpeg）；且 magic 須與宣告 type 相符，
 * 不符不誤播。格式碼與 sd_media audio_format_t 數值一致（.c 內 static assert）。 */
#ifndef AUDIO_TTS_CORE_H
#define AUDIO_TTS_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define AUDIO_TTS_FMT_UNKNOWN 0
#define AUDIO_TTS_FMT_WAV     1
#define AUDIO_TTS_FMT_MP3     2
#define AUDIO_TTS_MAX_BYTES   (256U * 1024U)

typedef enum {
    AUDIO_TTS_OK = 0,
    AUDIO_TTS_ERR_ARG,
    AUDIO_TTS_ERR_TOO_LARGE,   /* >256KB：明確截斷錯誤，不部分播放 */
    AUDIO_TTS_ERR_UNSUPPORTED, /* 未知/缺失 content type */
    AUDIO_TTS_ERR_MISMATCH     /* magic 與宣告 type 不符 */
} audio_tts_check_t;

static inline int audio_tts_mime_eq(const char *mime, size_t mime_len,
                                    const char *known)
{
    size_t klen = strlen(known);
    if (mime_len != klen) return 0;
    for (size_t i = 0; i < klen; i++) {
        char a = mime[i], b = known[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

/* 解析 mime（容忍前後空白與 ;參數，如 "audio/wav; charset=binary"）。 */
static inline int audio_tts_format_from_content_type(const char *content_type)
{
    if (content_type == NULL) return AUDIO_TTS_FMT_UNKNOWN;
    while (*content_type == ' ' || *content_type == '\t') content_type++;
    size_t len = 0;
    while (content_type[len] != '\0' && content_type[len] != ';' &&
           content_type[len] != ' ' && content_type[len] != '\t')
        len++;
    static const char *const wav_types[] = {
        "audio/wav", "audio/x-wav", "audio/wave", "audio/vnd.wave"
    };
    static const char *const mp3_types[] = {
        "audio/mpeg", "audio/mp3", "audio/x-mpeg", "audio/mpeg3"
    };
    for (size_t i = 0; i < sizeof(wav_types) / sizeof(wav_types[0]); i++)
        if (audio_tts_mime_eq(content_type, len, wav_types[i]))
            return AUDIO_TTS_FMT_WAV;
    for (size_t i = 0; i < sizeof(mp3_types) / sizeof(mp3_types[0]); i++)
        if (audio_tts_mime_eq(content_type, len, mp3_types[i]))
            return AUDIO_TTS_FMT_MP3;
    return AUDIO_TTS_FMT_UNKNOWN;
}

static inline int audio_tts_magic_matches(int fmt, const uint8_t *data, size_t len)
{
    if (data == NULL) return 0;
    if (fmt == AUDIO_TTS_FMT_WAV)
        return len >= 12U && memcmp(data, "RIFF", 4) == 0 &&
               memcmp(data + 8, "WAVE", 4) == 0;
    if (fmt == AUDIO_TTS_FMT_MP3) {
        if (len >= 3U && memcmp(data, "ID3", 3) == 0) return 1;
        /* MPEG frame sync：11 bits 全 1，layer bits 不得為保留值 00 */
        return len >= 2U && data[0] == 0xFFU && (data[1] & 0xE0U) == 0xE0U &&
               (data[1] & 0x06U) != 0U;
    }
    return 0;
}

static inline audio_tts_check_t audio_tts_validate(const uint8_t *data, size_t len,
                                                   const char *content_type,
                                                   int *out_fmt)
{
    if (out_fmt != NULL) *out_fmt = AUDIO_TTS_FMT_UNKNOWN;
    if (data == NULL || len == 0U) return AUDIO_TTS_ERR_ARG;
    if (len > AUDIO_TTS_MAX_BYTES) return AUDIO_TTS_ERR_TOO_LARGE;
    int fmt = audio_tts_format_from_content_type(content_type);
    if (fmt == AUDIO_TTS_FMT_UNKNOWN) return AUDIO_TTS_ERR_UNSUPPORTED;
    if (!audio_tts_magic_matches(fmt, data, len)) return AUDIO_TTS_ERR_MISMATCH;
    if (out_fmt != NULL) *out_fmt = fmt;
    return AUDIO_TTS_OK;
}

#endif /* AUDIO_TTS_CORE_H */
