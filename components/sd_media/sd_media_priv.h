#pragma once
/* sd_media 內部共享（G-05/G-11 拆分）：core/wav/mp3/logger 共用 ctx 與 SD 鎖。
 * SD 鎖為 board_get_sd_mutex() 非遞迴 mutex：持鎖期間禁止呼叫會再取鎖的
 * sd_media_* 公開 API（append/purge/get_free_mb 等），避免逾時/死結。 */
#include <stdbool.h>
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2s_std.h"
#include "sdmmc_cmd.h"
#include "sd_media.h"
#include "sd_media_logger.h"

#define SD_MOUNT_POINT       "/sdcard"
#define SD_AUDIO_CHUNK_BYTES 4096U

typedef struct {
    bool              mounted;
    sdmmc_card_t     *card;
    i2s_chan_handle_t local_tx_chan;
    volatile bool     playing;
    volatile bool     stop_requested;
} sd_media_ctx_t;

extern sd_media_ctx_t g_sd_ctx;

bool      sd_media_lock(void);
void      sd_media_unlock(void);
/* Close fp under the SD lock when possible, but ALWAYS fclose:
 * skipping fclose on lock timeout leaked the FILE (audit fix, 10
 * sites in wav/mp3 players). Closing unlocked is the lesser evil
 * vs a guaranteed leak; playback already stopped at this point. */
static inline void sd_media_fclose(FILE *fp)
{
    if (fp == NULL) return;
    bool locked = sd_media_lock();
    fclose(fp);
    if (locked) sd_media_unlock();
}
/* 呼叫端須已持 SD 鎖。查詢失敗回錯誤碼（與 free=0 卡滿嚴格區分，
 * 避免 purge/append 因暫時性查詢失敗誤判卡滿而刪檔或拒寫）。 */
esp_err_t sd_media_free_bytes_locked(uint64_t *out_free_bytes);
esp_err_t sd_media_ensure_dir(const char *dir_path);
esp_err_t sd_media_acquire_i2s_tx(uint32_t sample_rate, i2s_chan_handle_t *out_chan);
esp_err_t sd_media_play_wav_file(const char *filepath);
esp_err_t sd_media_play_mp3_file(const char *filepath);
esp_err_t sd_media_play_wav_mem(const uint8_t *buf, size_t len);
esp_err_t sd_media_play_mp3_mem(const uint8_t *buf, size_t len);
/* logger 內部：舊 batch-header 檔隔離與 sensor_offline 合併（sd_media_init 呼叫，
 * 呼叫端不得持 SD 鎖）。 */
esp_err_t sd_media_logger_migrate_legacy(void);
/* 以下兩者呼叫端須已持 SD 鎖。 */
bool      sd_media_logger_file_is_legacy_batch(const char *path);
esp_err_t sd_media_logger_rename_suffix_locked(uint32_t date, const char *ext);
