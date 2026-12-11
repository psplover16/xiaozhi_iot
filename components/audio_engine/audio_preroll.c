/* T-03-04：PSRAM 500ms 循環滾動預錄緩衝。
 * 待機時 Core 1 音訊任務持續 push 麥克風單聲道 PCM（舊資料自動覆寫）；
 * VAD/喚醒觸發時 extract 一次性導出，拼接在語音辨識流最前段，避免吞字。
 * 緩衝強制配置於 Octal PSRAM（紅線）；push/extract 以 mutex 保護，
 * 兩者皆在任務上下文呼叫（非 ISR）。 */
#include "audio_engine.h"
#include "audio_preroll_core.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "audio_preroll";

static audio_preroll_core_t s_core = {0};
static SemaphoreHandle_t    s_mutex = NULL;

esp_err_t audio_preroll_init(uint32_t duration_ms)
{
    size_t cap = audio_preroll_samples_for_ms(duration_ms);
    if (cap == 0U) return ESP_ERR_INVALID_ARG;
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_core.buf != NULL && s_core.cap == cap) {
        xSemaphoreGive(s_mutex);
        return ESP_OK; /* 冪等：同容量重複 init 不重配、不清資料 */
    }
    int16_t *buf = (int16_t *)heap_caps_malloc(cap * sizeof(int16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        xSemaphoreGive(s_mutex);
        ESP_LOGE(TAG, "PSRAM preroll alloc failed (%u samples)", (unsigned)cap);
        return ESP_ERR_NO_MEM;
    }
    heap_caps_free(s_core.buf);
    audio_preroll_core_init(&s_core, buf, cap);
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "preroll ready: %lu ms, %u samples in PSRAM",
             (unsigned long)duration_ms, (unsigned)cap);
    return ESP_OK;
}

void audio_preroll_push(const int16_t *samples, size_t count)
{
    if (s_mutex == NULL || samples == NULL || count == 0U) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    audio_preroll_core_push(&s_core, samples, count);
    xSemaphoreGive(s_mutex);
}

size_t audio_preroll_extract(int16_t *out_buf, size_t max_count)
{
    if (s_mutex == NULL || out_buf == NULL || max_count == 0U) return 0U;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t n = audio_preroll_core_extract(&s_core, out_buf, max_count);
    xSemaphoreGive(s_mutex);
    return n;
}

size_t audio_preroll_available(void)
{
    if (s_mutex == NULL) return 0U;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    size_t n = s_core.count;
    xSemaphoreGive(s_mutex);
    return n;
}

void audio_preroll_clear(void)
{
    if (s_mutex == NULL) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    audio_preroll_core_clear(&s_core);
    xSemaphoreGive(s_mutex);
}
