/**
 * @file web_api_util.c
 * @brief Shared HTTP/JSON helpers split out of web_api.c (was 304 lines,
 *        G-11). Behaviour unchanged.
 */
#include "web_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

void web_api_json_escape(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0U) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0' && (di + 2U) < dst_len; si++) {
        unsigned char c = (unsigned char)src[si];
        if (c == '"' || c == '\\') {
            dst[di++] = '\\';
            dst[di++] = (char)c;
        } else if (c >= 0x20U) {
            dst[di++] = (char)c;
        }
    }
    dst[di] = '\0';
}

static void url_decode(char *dst, size_t dst_len, const char *src)
{
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0' && (di + 1U) < dst_len; si++) {
        if (src[si] == '+') {
            dst[di++] = ' ';
        } else if (src[si] == '%' &&
                   isxdigit((unsigned char)src[si + 1]) &&
                   isxdigit((unsigned char)src[si + 2])) {
            char hex[3] = { src[si + 1], src[si + 2], '\0' };
            dst[di++] = (char)strtol(hex, NULL, 16);
            si += 2;
        } else {
            dst[di++] = src[si];
        }
    }
    dst[di] = '\0';
}

bool web_api_extract_form_field(const char *body, const char *key,
                                char *out_val, size_t out_len)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p != NULL && *p != '\0') {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *val_start = p + klen + 1U;
            const char *amp = strchr(val_start, '&');
            size_t raw_len = (amp != NULL) ? (size_t)(amp - val_start) : strlen(val_start);
            char raw_buf[256];
            if (raw_len >= sizeof(raw_buf)) {
                raw_len = sizeof(raw_buf) - 1U;
            }
            memcpy(raw_buf, val_start, raw_len);
            raw_buf[raw_len] = '\0';
            url_decode(out_val, out_len, raw_buf);
            return true;
        }
        const char *next = strchr(p, '&');
        p = (next != NULL) ? (next + 1U) : NULL;
    }
    return false;
}

bool web_api_recv_post_body(httpd_req_t *req, char *out_body, size_t buf_len)
{
    if (req->content_len == 0 || (size_t)req->content_len >= buf_len) {
        return false;
    }
    size_t received = 0;
    while (received < (size_t)req->content_len) {
        int r = httpd_req_recv(req, out_body + received,
                               (size_t)req->content_len - received);
        if (r <= 0) {
            return false;
        }
        received += (size_t)r;
    }
    out_body[received] = '\0';
    return true;
}

esp_err_t web_api_send_static(httpd_req_t *req,
                              const uint8_t *start,
                              const uint8_t *end,
                              const char *content_type,
                              const char *cache_ctrl)
{
    size_t len = (size_t)(end - start);
    if (len > 0U && start[len - 1U] == '\0') {
        len--;
    }
    httpd_resp_set_type(req, content_type);
    if (cache_ctrl != NULL) {
        httpd_resp_set_hdr(req, "Cache-Control", cache_ctrl);
    }
    return httpd_resp_send(req, (const char *)start, (ssize_t)len);
}
