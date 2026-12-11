/**
 * @file sr_engine_tasks.c
 * @brief G-11 split from sr_engine.c (was 331 lines): Core 1 feed /
 *        detect tasks. Behaviour unchanged; shared engine state is
 *        reached only through sr_engine_priv.h accessors.
 */
#include "sr_engine_priv.h"
#include "audio_engine_priv.h"
#include "aec_ref.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"

static const char *TAG = "sr_engine";
static bool s_tasks_started = false;

static void task_sr_feed(void *arg)
{
    (void)arg;
    const size_t chunk_frames = (size_t)sr_priv_afe()->get_feed_chunksize(sr_priv_afe_data());
    const size_t feed_ch      = (size_t)sr_priv_afe()->get_feed_channel_num(sr_priv_afe_data());
    const size_t mic_bytes    = chunk_frames * 2U * sizeof(int16_t);

    int16_t *mic_buf  = heap_caps_malloc(mic_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *ref_buf  = heap_caps_malloc(chunk_frames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *feed_buf = heap_caps_malloc(chunk_frames * feed_ch * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mic_buf == NULL || ref_buf == NULL || feed_buf == NULL) {
        heap_caps_free(mic_buf);
        heap_caps_free(ref_buf);
        heap_caps_free(feed_buf);
        vTaskDelete(NULL);
        return;
    }

    uint8_t *mic_raw = (uint8_t *)mic_buf;
    size_t filled = 0U;
    while (1) {
        size_t item_size = 0U;
        uint8_t *item = (uint8_t *)xRingbufferReceiveUpTo(
            sr_priv_pcm_rb(), &item_size, pdMS_TO_TICKS(50), mic_bytes - filled);
        if (item != NULL && item_size > 0U) {
            memcpy(mic_raw + filled, item, item_size);
            vRingbufferReturnItem(sr_priv_pcm_rb(), item);
            filled += item_size;
            if (filled >= mic_bytes) {
                if (feed_ch == 3U) {
                    (void)aec_ref_read(ref_buf, chunk_frames);
                    for (size_t i = 0; i < chunk_frames; i++) {
                        feed_buf[i * 3U]      = mic_buf[i * 2U];
                        feed_buf[i * 3U + 1U] = mic_buf[i * 2U + 1U];
                        feed_buf[i * 3U + 2U] = ref_buf[i];
                    }
                } else {
                    memcpy(feed_buf, mic_buf, mic_bytes);
                }
                sr_priv_afe()->feed(sr_priv_afe_data(), feed_buf);
                filled = 0U;
            }
        }
    }
}

static void task_sr_detect(void *arg)
{
    (void)arg;
    while (1) {
        afe_fetch_result_t *res = sr_priv_afe()->fetch(sr_priv_afe_data());
        if (res == NULL || res->ret_value == ESP_FAIL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (res->data != NULL && res->data_size > 0) {
            audio_engine_push_afe_mono(res->data, (size_t)res->data_size / sizeof(int16_t));
        }
        if (sr_priv_state() == SR_STATE_WAKE_LISTEN) {
            if (res->wakeup_state == WAKENET_DETECTED) {
                sr_priv_afe()->disable_wakenet(sr_priv_afe_data());
                sr_priv_mn()->clean(sr_priv_mn_data());
                sr_priv_mark_cmd_start();
                sr_priv_set_state(SR_STATE_CMD_LISTEN);
                sr_priv_emit_cmd(VOICE_CMD_WAKEUP);
            }
            continue;
        }
        if (sr_priv_state() == SR_STATE_CMD_LISTEN) {
            if (sr_engine_poll_timeout()) {
                ESP_LOGI(TAG, "離線命令視窗逾時 (6000ms)，退回喚醒監聽");
                continue;
            }
            esp_mn_state_t mn_state = sr_priv_mn()->detect(sr_priv_mn_data(), res->data);
            if (mn_state == ESP_MN_STATE_DETECTED) {
                esp_mn_results_t *mn_res = sr_priv_mn()->get_results(sr_priv_mn_data());
                if (mn_res != NULL && mn_res->num > 0) {
                    int cmd_idx = mn_res->command_id[0];
                    voice_cmd_id_t mapped = sr_priv_mapped_cmd(cmd_idx);
                    if (mapped != VOICE_CMD_NONE) {
                        sr_priv_emit_cmd(mapped);
                    }
                }
                sr_priv_return_to_wake_listen();
            } else if (mn_state == ESP_MN_STATE_TIMEOUT) {
                sr_priv_return_to_wake_listen();
            }
        }
    }
}

esp_err_t sr_tasks_start(void)
{
    if (s_tasks_started) return ESP_OK;

    size_t drain_sz = 0U;
    void *drain_ptr = NULL;
    while ((drain_ptr = xRingbufferReceiveUpTo(sr_priv_pcm_rb(), &drain_sz, 0, SR_PCM_RINGBUF_BYTES)) != NULL) {
        vRingbufferReturnItem(sr_priv_pcm_rb(), drain_ptr);
    }

    if (xTaskCreatePinnedToCore(task_sr_feed, "task_sr_feed", SR_FEED_TASK_STACK,
                                NULL, SR_FEED_TASK_PRIO, NULL, SR_CORE_ID) != pdPASS ||
        xTaskCreatePinnedToCore(task_sr_detect, "task_sr_detect", SR_DETECT_TASK_STACK,
                                NULL, SR_DETECT_TASK_PRIO, NULL, SR_CORE_ID) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_tasks_started = true;
    return ESP_OK;
}
