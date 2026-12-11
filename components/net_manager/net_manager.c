#include "net_manager_priv.h"
#include "board_bsp.h"

#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "net_manager";

#define SYNC_RETRY_INTERVAL_MS  10000U
#define BTN_POLL_INTERVAL_MS    20U
#define LIVE_QUEUE_LEN          32U
#define LIVE_UPLOAD_BATCH_MAX   16U

static SemaphoreHandle_t    s_net_mutex         = NULL;
static QueueHandle_t        s_live_rec_queue    = NULL;
static TaskHandle_t         s_net_task          = NULL;
static net_manager_hooks_t  s_hooks             = {0};

static volatile bool        s_sta_has_ip        = false;
static volatile bool        s_need_got_ip_cb    = false;
static volatile bool        s_need_history_sync = false;
static TickType_t           s_last_sync_tick    = 0;
static bool                 s_initialized       = false;

bool net_mgr_is_sta_connected(void)
{
    return s_sta_has_ip;
}

void net_mgr_set_sta_connected(bool connected, const char *ip_str)
{
    (void)ip_str;
    s_sta_has_ip = connected;
}

void net_mgr_query_storage_status(uint16_t *out_eeprom_cnt,
                                  bool *out_sd_mounted,
                                  uint32_t *out_sd_free_mb)
{
    if (s_hooks.get_storage_status != NULL) {
        s_hooks.get_storage_status(out_eeprom_cnt, out_sd_mounted,
                                   out_sd_free_mb, s_hooks.user_ctx);
    } else {
        *out_eeprom_cnt = 0;
        *out_sd_mounted = false;
        *out_sd_free_mb = 0;
    }
}

void net_mgr_notify_mode(net_mode_t mode, const char *info)
{
    if (s_hooks.on_mode_changed != NULL) {
        s_hooks.on_mode_changed(mode, info, s_hooks.user_ctx);
    }
}

void net_mgr_notify_got_ip(void)
{
    s_need_got_ip_cb = true;
}

void net_mgr_notify_config_saved(const sys_config_t *cfg)
{
    if (s_hooks.on_config_saved != NULL && cfg != NULL) {
        s_hooks.on_config_saved(cfg, s_hooks.user_ctx);
    }
}

void net_mgr_notify_play_file(const char *filepath)
{
    if (s_hooks.on_play_audio_file != NULL && filepath != NULL) {
        (void)s_hooks.on_play_audio_file(filepath, s_hooks.user_ctx);
    }
}

void net_mgr_notify_tts_ready(const uint8_t *data, size_t len,
                              const char *content_type)
{
    if (s_hooks.on_tts_audio_ready != NULL && data != NULL && len > 0U) {
        (void)s_hooks.on_tts_audio_ready(data, len, content_type, s_hooks.user_ctx);
    }
}

bool net_mgr_is_audio_busy(void)
{
    if (s_hooks.is_audio_busy != NULL) {
        return s_hooks.is_audio_busy(s_hooks.user_ctx);
    }
    return false;
}

esp_err_t net_mgr_get_sys_status(sys_status_snapshot_t *out_status)
{
    if (out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_status, 0, sizeof(sys_status_snapshot_t));
    if (s_hooks.get_sys_status != NULL) {
        return s_hooks.get_sys_status(out_status, s_hooks.user_ctx);
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t net_mgr_exec_ctrl_cmd(ctrl_cmd_id_t cmd)
{
    if (s_hooks.exec_ctrl_cmd != NULL) {
        return s_hooks.exec_ctrl_cmd(cmd, s_hooks.user_ctx);
    }
    return ESP_ERR_NOT_SUPPORTED;
}

void net_mgr_trigger_history_sync(void)
{
    s_need_history_sync = true;
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        net_mode_ctrl_on_sta_start();
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        net_mode_ctrl_on_sta_disconnected();
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)event_data;
        char ip_str[20];
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&evt->ip_info.ip));
        ESP_LOGI(TAG, "STA 取得 IP: %s", ip_str);
        net_mode_ctrl_on_got_ip(ip_str);
    }
}

static void process_record_pipeline(void)
{
    if (s_live_rec_queue == NULL) {
        return;
    }

    sensor_record_t batch[LIVE_UPLOAD_BATCH_MAX];
    size_t count = 0;
    while (count < LIVE_UPLOAD_BATCH_MAX &&
           xQueueReceive(s_live_rec_queue, &batch[count], 0) == pdTRUE) {
        count++;
    }
    if (count == 0) {
        return;
    }

    bool can_live = net_mode_ctrl_is_cloud_active() && sync_engine_is_live_unlocked();
    if (can_live && net_mgr_http_upload_batch(batch, count) == ESP_OK) {
        return;
    }
    if (s_hooks.on_offline_record != NULL) {
        for (size_t i = 0; i < count; i++) {
            (void)s_hooks.on_offline_record(&batch[i], s_hooks.user_ctx);
        }
    }
}

static void task_net_manager(void *arg)
{
    (void)arg;

    while (1) {
        net_mode_ctrl_poll();

        if (s_need_got_ip_cb) {
            s_need_got_ip_cb = false;
            if (s_hooks.on_got_ip != NULL) {
                s_hooks.on_got_ip(s_hooks.user_ctx);
            }
        }

        if (net_mode_ctrl_is_cloud_active() && !sync_engine_is_live_unlocked()) {
            TickType_t now = xTaskGetTickCount();
            if (s_need_history_sync ||
                (now - s_last_sync_tick) >= pdMS_TO_TICKS(SYNC_RETRY_INTERVAL_MS)) {
                s_need_history_sync = false;
                s_last_sync_tick    = now;
                (void)sync_engine_execute(net_mgr_http_upload_batch);
            }
        }

        process_record_pipeline();

        int64_t now_ms = esp_timer_get_time() / 1000LL;
        net_mode_ctrl_process_button(board_btn_is_pressed(), now_ms);

        vTaskDelay(pdMS_TO_TICKS(BTN_POLL_INTERVAL_MS));
    }
}

esp_err_t net_manager_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    s_net_mutex      = xSemaphoreCreateMutex();
    s_live_rec_queue = xQueueCreate(LIVE_QUEUE_LEN, sizeof(sensor_record_t));
    if (s_net_mutex == NULL || s_live_rec_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    if (esp_netif_create_default_wifi_sta() == NULL ||
        esp_netif_create_default_wifi_ap() == NULL) {
        return ESP_FAIL;
    }

    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wifi_cfg);
    if (err != ESP_OK) {
        return err;
    }

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               &wifi_event_handler, NULL));

    net_config_store_init();
    net_mode_ctrl_init(board_btn_is_pressed());

    err = voice_cloud_init();
    if (err != ESP_OK) {
        return err;
    }

    if (xTaskCreatePinnedToCore(task_net_manager, "net_sync_task",
                                8192, NULL, 3, &s_net_task, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    s_initialized = true;
    return ESP_OK;
}

void net_manager_register_hooks(const net_manager_hooks_t *hooks)
{
    if (hooks != NULL) {
        s_hooks = *hooks;
    } else {
        memset(&s_hooks, 0, sizeof(s_hooks));
    }
}

esp_err_t net_manager_set_mode(net_mode_t mode)
{
    return net_mode_ctrl_set_legacy_mode(mode);
}

net_mode_t net_manager_get_mode(void)
{
    return net_mode_ctrl_get_legacy_mode();
}

esp_err_t net_manager_submit_record(const sensor_record_t *rec)
{
    if (rec == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_live_rec_queue != NULL &&
        xQueueSend(s_live_rec_queue, rec, 0) == pdTRUE) {
        return ESP_OK;
    }
    if (s_hooks.on_offline_record != NULL) {
        return s_hooks.on_offline_record(rec, s_hooks.user_ctx);
    }
    return ESP_ERR_NO_MEM;
}