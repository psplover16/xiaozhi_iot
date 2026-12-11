#include "net_manager_priv.h"
#include "cloud_proto_core.h"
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

#define NET_LOOP_INTERVAL_MS    20U
#define LIVE_QUEUE_LEN          32U
#define LIVE_UPLOAD_BATCH_MAX   16U

static SemaphoreHandle_t    s_net_mutex         = NULL;
static QueueHandle_t        s_live_rec_queue    = NULL;
static TaskHandle_t         s_net_task          = NULL;

static volatile bool        s_sta_has_ip        = false;
static volatile bool        s_need_got_ip_cb    = false;
static bool                 s_initialized       = false;

void net_mgr_flag_got_ip(void)
{
    s_need_got_ip_cb = true;
}

bool net_mgr_is_sta_connected(void)
{
    return s_sta_has_ip;
}

void net_mgr_set_sta_connected(bool connected, const char *ip_str)
{
    (void)ip_str;
    s_sta_has_ip = connected;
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

    /* G-06A: only the ACK-accepted prefix is done; the unACKed tail
     * (partial ACK, epoch split, or any failure) goes offline. */
    size_t accepted = 0;
    bool can_live = net_mode_ctrl_is_cloud_active() && sync_engine_is_live_unlocked();
    if (can_live) {
        (void)net_mgr_http_upload_batch(batch, count, &accepted);
        if (accepted > count) accepted = 0;
    }
    if (net_mgr_hooks()->on_offline_record != NULL) {
        for (size_t i = accepted; i < count; i++) {
            (void)net_mgr_hooks()->on_offline_record(&batch[i], net_mgr_hooks()->user_ctx);
        }
        if (accepted < count) {
            /* UnACKed tail is offline now: lock live and re-drain it
             * before any newer record uploads directly (T-06-01). */
            sync_pipeline_trigger();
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
            if (net_mgr_hooks()->on_got_ip != NULL) {
                net_mgr_hooks()->on_got_ip(net_mgr_hooks()->user_ctx);
            }
        }

        /* T-06-01: three-stage drain (trigger/backoff inside). */
        sync_pipeline_poll(net_mode_ctrl_is_cloud_active(),
                           net_mgr_http_upload_batch,
                           esp_timer_get_time() / 1000LL);

        process_record_pipeline();

        /* Button sampling: main/button_controller task (T-06-02),
         * so gestures stay live while this task drains/uploads. */
        vTaskDelay(pdMS_TO_TICKS(NET_LOOP_INTERVAL_MS));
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
    if (net_mgr_hooks()->on_offline_record != NULL) {
        esp_err_t err = net_mgr_hooks()->on_offline_record(
            rec, net_mgr_hooks()->user_ctx);
        if (err == ESP_OK) sync_pipeline_trigger(); /* drain before live */
        return err;
    }
    return ESP_ERR_NO_MEM;
}