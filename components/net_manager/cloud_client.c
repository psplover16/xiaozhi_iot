/**
 * @file cloud_client.c
 * @brief G-06A: cloud protocol transport. Records batch upload with
 *        ACK-gated advancement, device identity, and the Web
 *        test-connection probe. Pure protocol decisions live in
 *        cloud_proto_core.h; this file only moves bytes and must
 *        never delete/mark data itself (callers advance only by the
 *        accepted count returned here). Token goes into the
 *        Authorization header only: never logged, never echoed.
 */
#include "net_manager_priv.h"
#include "cloud_proto_core.h"
#include <stdio.h>
#include <string.h>
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_mac.h"
#include "esp_log.h"

static const char *TAG = "cloud_client";
#define CLOUD_HTTP_TIMEOUT_MS 5000U
#define CLOUD_RESP_MAX        512U

static char s_device_id[CLOUD_DEVICE_ID_LEN] = {0};

const char *cloud_device_id(void)
{
    if (s_device_id[0] == '\0') {
        uint8_t mac[6] = {0};
        if (esp_efuse_mac_get_default(mac) != ESP_OK ||
            !cloud_device_id_format(mac, s_device_id, sizeof(s_device_id))) {
            /* eFuse read failure: stable all-zero id beats crashing;
             * factory reset never changes the real MAC-derived id. */
            (void)cloud_device_id_format(mac, s_device_id,
                                         sizeof(s_device_id));
            ESP_LOGW(TAG, "eFuse MAC read failed, device id degraded");
        }
    }
    return s_device_id;
}

static esp_http_client_handle_t cloud_client_init(const char *url,
                                                  const sys_config_t *cfg,
                                                  int method)
{
    esp_http_client_config_t http_cfg = {
        .url = url,
        .method = method,
        .timeout_ms = CLOUD_HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach, /* https verify */
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (client == NULL) return NULL;
    char auth[160]; /* "Bearer " + max 127-char token */
    snprintf(auth, sizeof(auth), "Bearer %s", cfg->cloud_token);
    esp_http_client_set_header(client, "Authorization", auth);
    esp_http_client_set_header(client, "X-Device-Id", cloud_device_id());
    memset(auth, 0, sizeof(auth));
    return client;
}

/* POST body, read up to CLOUD_RESP_MAX response bytes. Returns HTTP
 * status, or 0 on transport failure (ACK may have been lost). */
static int cloud_post(const char *url, const sys_config_t *cfg,
                      const char *content_type, const char *body,
                      size_t body_len, char *resp, size_t resp_len)
{
    esp_http_client_handle_t client =
        cloud_client_init(url, cfg, HTTP_METHOD_POST);
    if (client == NULL) return 0;
    esp_http_client_set_header(client, "Content-Type", content_type);
    int status = 0;
    if (esp_http_client_open(client, (int)body_len) == ESP_OK) {
        size_t sent = 0;
        while (sent < body_len) {
            int w = esp_http_client_write(client, body + sent,
                                          (int)(body_len - sent));
            if (w <= 0) break;
            sent += (size_t)w;
        }
        if (sent == body_len) {
            (void)esp_http_client_fetch_headers(client);
            status = esp_http_client_get_status_code(client);
            size_t rx = 0;
            while (resp != NULL && rx + 1U < resp_len) {
                int r = esp_http_client_read(client, resp + rx,
                                             (int)(resp_len - 1U - rx));
                if (r <= 0) break;
                rx += (size_t)r;
            }
            if (resp != NULL && resp_len > 0U) resp[rx] = '\0';
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return status;
}

static const char *eligibility_msg(cloud_eligibility_t e)
{
    switch (e) {
    case CLOUD_INELIGIBLE_DISABLED: return "雲端已關閉";
    case CLOUD_INELIGIBLE_NO_URL:   return "尚未設定 API Base URL";
    case CLOUD_INELIGIBLE_BAD_URL:  return "API Base URL 格式不支援（僅 http/https）";
    case CLOUD_INELIGIBLE_NO_TOKEN: return "尚未設定 Token";
    default:                        return "可上傳";
    }
}

/* Upload one segment of the peeked batch. ESP_OK + *out_accepted>0 is
 * the only outcome under which the caller may advance/mark records;
 * every failure leaves accepted=0 and all data retained. */
esp_err_t net_mgr_http_upload_batch(const sensor_record_t *batch,
                                    size_t count, size_t *out_accepted)
{
    if (out_accepted != NULL) *out_accepted = 0U;
    if (batch == NULL || count == 0U || out_accepted == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    cloud_eligibility_t elig = cloud_check_eligible(
        cfg.cloud_enabled != 0U, cfg.server_url, cfg.cloud_token);
    if (elig != CLOUD_ELIGIBLE) {
        ESP_LOGW(TAG, "不上傳（%s），保留 %u 筆離線資料",
                 eligibility_msg(elig), (unsigned)count);
        return ESP_ERR_INVALID_STATE;
    }
    size_t seg = cloud_segment_len(batch, count);
    if (seg == 0U) {
        ESP_LOGW(TAG, "批次首筆 CRC32 無效或 epoch 異常，保留資料不刪除");
        return ESP_ERR_INVALID_RESPONSE;
    }
    char url[192];
    if (!cloud_endpoint_build(cfg.server_url, CLOUD_RECORDS_PATH,
                              url, sizeof(url))) {
        return ESP_ERR_INVALID_STATE;
    }
    char *json = heap_caps_malloc(CLOUD_BATCH_JSON_MAX,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (json == NULL) {
        json = heap_caps_malloc(CLOUD_BATCH_JSON_MAX, MALLOC_CAP_8BIT);
    }
    if (json == NULL) return ESP_ERR_NO_MEM;
    int json_len = cloud_batch_build_json(batch, seg, cloud_device_id(),
                                          json, CLOUD_BATCH_JSON_MAX);
    if (json_len < 0) {
        heap_caps_free(json);
        return ESP_ERR_INVALID_SIZE;
    }
    char resp[CLOUD_RESP_MAX] = {0};
    int status = cloud_post(url, &cfg, CLOUD_RECORDS_CTYPE, json,
                            (size_t)json_len, resp, sizeof(resp));
    heap_caps_free(json);
    size_t accepted = 0;
    cloud_ack_result_t r =
        cloud_ack_evaluate(status, resp, batch, seg, &accepted);
    switch (r) {
    case CLOUD_ACK_FULL:
        *out_accepted = accepted;
        ESP_LOGI(TAG, "批次 ACK 完整：%u 筆 (seq %u~%u)",
                 (unsigned)accepted, (unsigned)batch[0].seq_id,
                 (unsigned)batch[seg - 1U].seq_id);
        return ESP_OK;
    case CLOUD_ACK_PARTIAL:
        *out_accepted = accepted;
        ESP_LOGW(TAG, "partial ACK：推進 %u/%u 筆，其餘保留重傳",
                 (unsigned)accepted, (unsigned)seg);
        return ESP_OK;
    case CLOUD_ACK_AUTH:
        ESP_LOGW(TAG, "Token 被拒絕 (HTTP %d)，保留資料並退避", status);
        return ESP_ERR_INVALID_STATE;
    case CLOUD_ACK_UNCONFIRMED:
        ESP_LOGW(TAG, "HTTP %d 但 ACK 缺失/無效，視為未確認保留重傳",
                 status);
        return ESP_ERR_INVALID_RESPONSE;
    default:
        ESP_LOGW(TAG, "上傳未確認 (status %d)，保留資料並退避", status);
        return ESP_FAIL;
    }
}

/* Web test-connection: GET {base}/v1/health with Token + device id.
 * Carries no sensor data and touches no storage, so it cannot delete
 * or mark unsynced records. Writes a user message, returns ok flag. */
bool cloud_test_connection(char *msg, size_t msg_len)
{
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    cloud_eligibility_t elig = cloud_check_eligible(
        true, cfg.server_url, cfg.cloud_token);
    const char *text = NULL;
    bool ok = false;
    if (elig != CLOUD_ELIGIBLE) {
        text = eligibility_msg(elig);
    } else {
        char url[192];
        if (!cloud_endpoint_build(cfg.server_url, CLOUD_HEALTH_PATH,
                                  url, sizeof(url))) {
            text = eligibility_msg(CLOUD_INELIGIBLE_BAD_URL);
        } else {
            esp_http_client_handle_t client =
                cloud_client_init(url, &cfg, HTTP_METHOD_GET);
            char resp[CLOUD_RESP_MAX] = {0};
            int status = 0;
            if (client != NULL) {
                if (esp_http_client_open(client, 0) == ESP_OK) {
                    (void)esp_http_client_fetch_headers(client);
                    status = esp_http_client_get_status_code(client);
                    size_t rx = 0;
                    while (rx + 1U < sizeof(resp)) {
                        int rd = esp_http_client_read(
                            client, resp + rx,
                            (int)(sizeof(resp) - 1U - rx));
                        if (rd <= 0) break;
                        rx += (size_t)rd;
                    }
                    resp[rx] = '\0';
                }
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
            }
            switch (cloud_health_evaluate(status, resp)) {
            case CLOUD_HEALTH_OK:
                ok = true;
                text = "連線成功：Base URL、Token 與協定版本 v1 驗證通過";
                break;
            case CLOUD_HEALTH_AUTH:
                text = "Token 被伺服器拒絕（401/403）";
                break;
            case CLOUD_HEALTH_NOT_DEPLOYED:
                text = "伺服器未部署 /v1/health（後端尚未就緒）";
                break;
            case CLOUD_HEALTH_PROTOCOL:
                text = "伺服器回應協定版本不符（需 schema_version=1）";
                break;
            case CLOUD_HEALTH_TRANSPORT:
                text = "無法連線至伺服器（檢查 URL 與網路）";
                break;
            default:
                text = "伺服器回應異常";
                break;
            }
            ESP_LOGI(TAG, "測試連線 status=%d ok=%d", status, (int)ok);
        }
    }
    if (msg != NULL && msg_len > 0U) {
        snprintf(msg, msg_len, "%s", text != NULL ? text : "");
    }
    return ok;
}
