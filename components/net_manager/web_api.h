#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* T-05-05: 註冊 /api/status 與 /dashboard（web_dashboard.c） */
esp_err_t register_web_dashboard_routes(httpd_handle_t server);

/* 註冊 /status 與 /api/control 控制路由 */
esp_err_t web_api_register_routes(httpd_handle_t httpd);

/* 共用靜態資源輸出（自動附帶 Content-Type 與 Cache-Control 標頭） */
esp_err_t web_api_send_static(httpd_req_t *req,
                              const uint8_t *start,
                              const uint8_t *end,
                              const char *content_type,
                              const char *cache_ctrl);

/* 設定存取守門：僅 AP 介面（Web 模式開啟中）可讀/改設定；
 * 區網 STA 只能看 dashboard/status，寫入回 403（web_access_core.h）。
 * 允許時回 true；拒絕時已送出 403，回 false，handler 直接 return。 */
bool web_api_require_config_access(httpd_req_t *req);
/* 同上判定但不送 403（dashboard 判斷是否記 AP 活動用） */
bool web_api_is_config_origin(httpd_req_t *req);

/* 共用 HTTP / JSON 輔助工具 */
void web_api_json_escape(char *dst, size_t dst_len, const char *src);
bool web_api_recv_post_body(httpd_req_t *req, char *out_body, size_t buf_len);
bool web_api_extract_form_field(const char *body, const char *key,
                                char *out_val, size_t out_len);

#ifdef __cplusplus
}
#endif