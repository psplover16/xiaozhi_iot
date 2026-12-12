#include "net_manager_priv.h"
#include "cloud_proto_core.h"
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_crt_bundle.h"

static const char *TAG = "voice_cloud";
#define SPEECH_QUEUE_LEN        4U
#define VOICE_CLOUD_TASK_STACK  8192U
#define VOICE_CLOUD_TASK_PRIO   4U
#define VOICE_HTTP_TIMEOUT_MS   VOICE_CLOUD_TIMEOUT_MS
#define VOICE_TTS_MAX_BYTES     (256U * 1024U)
#define VOICE_UPLOAD_CHUNK_SIZE 2048U
#define VOICE_READ_CHUNK_SIZE   2048U
/* pcm_data is a queue-owned PSRAM copy made at submit time: the
 * caller's recording buffer is reused by the next utterance and
 * must never be read asynchronously (audit fix). Task frees it. */
typedef struct {
    int16_t *pcm_data;
    size_t   pcm_bytes;
    uint32_t sample_rate_hz;
} speech_upload_req_t;
#define SPEECH_PCM_MAX_BYTES (1024U * 1024U)

static QueueHandle_t       s_speech_queue = NULL;
static TaskHandle_t        s_voice_task   = NULL;
static atomic_bool         s_abort_flag   = false;
static atomic_int_fast64_t s_abort_req_us = 0;

static inline bool should_abort_stream(void)
{
    return atomic_load(&s_abort_flag) || !net_manager_is_cloud_enabled();
}

void net_manager_abort_voice_stream(void)
{
    atomic_store(&s_abort_req_us, esp_timer_get_time());
    atomic_store(&s_abort_flag, true);
}

bool net_manager_is_voice_stream_aborted(void)
{
    return atomic_load(&s_abort_flag);
}

static esp_err_t stream_speech_and_receive_tts(const speech_upload_req_t *req)
{
    if (should_abort_stream()) {
        atomic_store(&s_abort_flag, false);
        return ESP_ERR_INVALID_STATE;
    }

    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);

    /* G-06A: same Base URL/Token rules as records upload. */
    if (cloud_check_eligible(cfg.cloud_enabled != 0U, cfg.server_url,
                             cfg.cloud_token) != CLOUD_ELIGIBLE) {
        ESP_LOGW(TAG, "雲端未就緒（關閉/URL/Token），不上傳語音");
        return ESP_ERR_INVALID_STATE;
    }
    char endpoint[192];
    esp_err_t err = voice_cloud_build_endpoint(cfg.server_url,
                                               CLOUD_VOICE_PATH,
                                               endpoint, sizeof(endpoint));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "未設定有效 HTTP(S) Server URL，無法上傳語音");
        return err;
    }

    uint8_t *tts_buf = (uint8_t *)heap_caps_malloc(VOICE_TTS_MAX_BYTES,
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (tts_buf == NULL) {
        ESP_LOGE(TAG, "PSRAM 分配 TTS 接收緩衝區失敗");
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_config_t http_cfg = {
        .url               = endpoint,
        .method            = HTTP_METHOD_POST,
        .timeout_ms        = VOICE_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (client == NULL) {
        heap_caps_free(tts_buf);
        return ESP_ERR_NO_MEM;
    }

    char rate_hdr[16];
    char ch_hdr[8];
    char bits_hdr[8];
    (void)voice_cloud_format_stream_headers(req->sample_rate_hz,
                                            rate_hdr, sizeof(rate_hdr),
                                            ch_hdr, sizeof(ch_hdr),
                                            bits_hdr, sizeof(bits_hdr));

    /* G-06A/G-07: Token + device id + raw-PCM headers. */
    char auth[160];
    snprintf(auth, sizeof(auth), "Bearer %s", cfg.cloud_token);
    esp_http_client_set_header(client, "Authorization", auth);
    memset(auth, 0, sizeof(auth));
    esp_http_client_set_header(client, "X-Device-Id", cloud_device_id());
    esp_http_client_set_header(client, "Content-Type", CLOUD_VOICE_CTYPE);
    esp_http_client_set_header(client, "X-Sample-Rate", rate_hdr);
    esp_http_client_set_header(client, "X-Channels", ch_hdr);
    esp_http_client_set_header(client, "X-Bits-Per-Sample", bits_hdr);

    err = esp_http_client_open(client, (int)req->pcm_bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "開啟雲端語音連線失敗: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        heap_caps_free(tts_buf);
        return err;
    }

    bool aborted = false;
    const uint8_t *src = (const uint8_t *)req->pcm_data;
    size_t sent_total = 0U;

    while (sent_total < req->pcm_bytes) {
        if (should_abort_stream()) {
            aborted = true;
            break;
        }
        size_t chunk = req->pcm_bytes - sent_total;
        if (chunk > VOICE_UPLOAD_CHUNK_SIZE) {
            chunk = VOICE_UPLOAD_CHUNK_SIZE;
        }
        int w = esp_http_client_write(client, (const char *)(src + sent_total), (int)chunk);
        if (w <= 0) {
            err = ESP_FAIL;
            break;
        }
        sent_total += (size_t)w;
    }

    size_t rx_total = 0U;
    char tts_content_type[64] = {0}; /* G-07：實際回應 type，不假設 mpeg */
    bool tts_truncated = false;
    if (err == ESP_OK && !aborted) {
        if (should_abort_stream()) {
            aborted = true;
        } else {
            (void)esp_http_client_fetch_headers(client);
            char *ct = NULL;
            if (esp_http_client_get_header(client, "Content-Type", &ct) == ESP_OK &&
                ct != NULL) {
                strncpy(tts_content_type, ct, sizeof(tts_content_type) - 1U);
            }
            int status = esp_http_client_get_status_code(client);
            if (status >= 200 && status < 300) {
                while (rx_total < VOICE_TTS_MAX_BYTES) {
                    if (should_abort_stream()) {
                        aborted = true;
                        break;
                    }
                    size_t to_read = VOICE_TTS_MAX_BYTES - rx_total;
                    if (to_read > VOICE_READ_CHUNK_SIZE) {
                        to_read = VOICE_READ_CHUNK_SIZE;
                    }
                    int r = esp_http_client_read(client,
                                                 (char *)(tts_buf + rx_total),
                                                 (int)to_read);
                    if (r < 0) {
                        err = ESP_FAIL;
                        break;
                    }
                    if (r == 0) {
                        break;
                    }
                    rx_total += (size_t)r;
                }
                if (err == ESP_OK && rx_total == VOICE_TTS_MAX_BYTES) {
                    char extra = 0;
                    int r = esp_http_client_read(client, &extra, 1);
                    if (r > 0) tts_truncated = true; /* >256KB 明確錯誤 */
                    else if (r < 0) err = ESP_FAIL;
                }
            } else {
                ESP_LOGW(TAG, "雲端語音回應異常 HTTP %d", status);
                err = ESP_FAIL;
            }
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (aborted || should_abort_stream()) {
        int64_t req_us = atomic_load(&s_abort_req_us);
        int64_t elapsed_ms = (req_us > 0) ? ((esp_timer_get_time() - req_us) / 1000LL) : 0LL;
        ESP_LOGI(TAG, "雲端語音串流已即時中斷 (耗時 %lld ms)", (long long)elapsed_ms);
        atomic_store(&s_abort_flag, false);
        heap_caps_free(tts_buf);
        return ESP_ERR_INVALID_STATE;
    }

    if (tts_truncated) {
        ESP_LOGW(TAG, "雲端 TTS 超過 256KB 上限，拒絕截斷播放");
        err = ESP_ERR_INVALID_SIZE;
    } else if (err == ESP_OK && rx_total > 0U) {
        ESP_LOGI(TAG, "已接收雲端 TTS 回覆 (%u Bytes, %s)，交由播報 Hook",
                 (unsigned)rx_total,
                 tts_content_type[0] ? tts_content_type : "(no content-type)");
        net_mgr_notify_tts_ready(tts_buf, rx_total,
                                 tts_content_type[0] ? tts_content_type : NULL);
    } else if (err == ESP_OK) {
        err = ESP_ERR_INVALID_RESPONSE;
    }

    heap_caps_free(tts_buf);
    return err;
}

static void task_voice_cloud(void *arg)
{
    (void)arg;
    speech_upload_req_t req;
    while (1) {
        if (xQueueReceive(s_speech_queue, &req, portMAX_DELAY) != pdTRUE)
            continue;
        if (atomic_load(&s_abort_flag)) {
            atomic_store(&s_abort_flag, false);
        } else if (!net_mode_ctrl_is_cloud_active()) {
            ESP_LOGI(TAG, "目前為離線或雲端關閉狀態，觸發本機離線提示音播報");
            net_mgr_notify_play_file(VOICE_OFFLINE_HINT_DEFAULT);
        } else {
            esp_err_t err = stream_speech_and_receive_tts(&req);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "雲端語音對話失敗 (%s)，降級播放離線提示音",
                         esp_err_to_name(err));
                net_mgr_notify_play_file(VOICE_OFFLINE_HINT_DEFAULT);
            }
        }
        heap_caps_free(req.pcm_data); /* queue-owned copy */
    }
}

esp_err_t voice_cloud_init(void)
{
    if (s_speech_queue == NULL) {
        s_speech_queue = xQueueCreate(SPEECH_QUEUE_LEN, sizeof(speech_upload_req_t));
        if (s_speech_queue == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (s_voice_task == NULL) {
        if (xTaskCreatePinnedToCore(task_voice_cloud, "voice_cloud_task",
                                    VOICE_CLOUD_TASK_STACK, NULL,
                                    VOICE_CLOUD_TASK_PRIO, &s_voice_task, 0) != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

esp_err_t net_manager_submit_speech(const int16_t *pcm_data, size_t pcm_bytes,
                                    uint32_t sample_rate_hz)
{
    if (pcm_data == NULL || pcm_bytes == 0U || sample_rate_hz == 0U ||
        pcm_bytes > SPEECH_PCM_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_speech_queue == NULL) {
        s_speech_queue = xQueueCreate(SPEECH_QUEUE_LEN,
                                      sizeof(speech_upload_req_t));
        if (s_speech_queue == NULL) return ESP_ERR_NO_MEM;
    }
    int16_t *copy = heap_caps_malloc(pcm_bytes,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (copy == NULL) copy = heap_caps_malloc(pcm_bytes, MALLOC_CAP_8BIT);
    if (copy == NULL) return ESP_ERR_NO_MEM;
    memcpy(copy, pcm_data, pcm_bytes); /* snapshot before next utterance */
    atomic_store(&s_abort_flag, false);
    speech_upload_req_t req = {.pcm_data = copy, .pcm_bytes = pcm_bytes,
                               .sample_rate_hz = sample_rate_hz};
    if (xQueueSend(s_speech_queue, &req, 0) != pdTRUE) {
        heap_caps_free(copy);
        ESP_LOGW(TAG, "語音上傳佇列已滿，丟棄本次語音請求");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
