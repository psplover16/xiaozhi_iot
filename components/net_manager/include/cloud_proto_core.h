#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "system_types.h"
#include "web_config_core.h"
#ifdef __cplusplus
extern "C" {
#endif
/* G-06A cloud protocol, device side (pure, host-testable). server_url
 * is an API Base URL. POST {base}/v1/records/batch (JSON v1, <=50,
 * ACK-gated), POST {base}/v1/voice/chat (raw PCM, G-07), GET
 * {base}/v1/health (test-connection probe: Base URL/Token/schema only,
 * NO sensor data, never deletes/marks; backend G-06B). Every request:
 * Authorization: Bearer <token> + X-Device-Id xiaozhi-<12 hex eFuse
 * MAC>; Token never logged. UnACKed data is never deleted: 2xx with
 * missing/malformed/non-prefix ACK = unconfirmed, retain and
 * retransmit same seq range (backend dedups device/epoch/seq). */

#define CLOUD_SCHEMA_VERSION   1U
#define CLOUD_BATCH_MAX        50U
#define CLOUD_BATCH_JSON_MAX   10240U
#define CLOUD_DEVICE_ID_LEN    21U /* "xiaozhi-" + 12 hex + NUL */
#define CLOUD_RECORDS_PATH     "/v1/records/batch"
#define CLOUD_VOICE_PATH       "/v1/voice/chat"
#define CLOUD_HEALTH_PATH      "/v1/health"
#define CLOUD_RECORDS_CTYPE    "application/json"
#define CLOUD_VOICE_CTYPE      "application/octet-stream" /* G-07 raw PCM */

static inline bool cloud_device_id_format(const uint8_t mac[6], char *out,
                                          size_t out_len)
{
    if (mac == NULL || out == NULL || out_len < CLOUD_DEVICE_ID_LEN) {
        return false;
    }
    int n = snprintf(out, out_len, "xiaozhi-%02x%02x%02x%02x%02x%02x",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return n == (int)CLOUD_DEVICE_ID_LEN - 1;
}

/* Join Base URL + path, normalizing trailing slashes; rejects empty
 * or non-http(s) bases (ws/wss included). */
static inline bool cloud_endpoint_build(const char *base, const char *path,
                                        char *out, size_t out_len)
{
    if (base == NULL || path == NULL || out == NULL || out_len == 0U ||
        base[0] == '\0' || !web_base_url_valid(base)) {
        return false;
    }
    size_t blen = strlen(base);
    while (blen > 0U && base[blen - 1U] == '/') blen--;
    int n = (path[0] == '/')
                ? snprintf(out, out_len, "%.*s%s", (int)blen, base, path)
                : snprintf(out, out_len, "%.*s/%s", (int)blen, base, path);
    return n >= 0 && (size_t)n < out_len;
}

typedef enum {
    CLOUD_ELIGIBLE = 0,
    CLOUD_INELIGIBLE_DISABLED, CLOUD_INELIGIBLE_NO_URL,
    CLOUD_INELIGIBLE_BAD_URL, CLOUD_INELIGIBLE_NO_TOKEN, /* retain */
} cloud_eligibility_t;

static inline cloud_eligibility_t cloud_check_eligible(bool cloud_enabled,
                                                       const char *base_url,
                                                       const char *token)
{
    if (!cloud_enabled) return CLOUD_INELIGIBLE_DISABLED;
    if (base_url == NULL || base_url[0] == '\0') return CLOUD_INELIGIBLE_NO_URL;
    if (!web_base_url_valid(base_url)) return CLOUD_INELIGIBLE_BAD_URL;
    if (token == NULL || token[0] == '\0' || !web_token_charset_valid(token)) {
        return CLOUD_INELIGIBLE_NO_TOKEN;
    }
    return CLOUD_ELIGIBLE;
}

/* History-sync retry backoff: 5s doubling, cap 5 min. */
static inline uint32_t cloud_backoff_ms(uint32_t attempt)
{
    if (attempt >= 6U) return 300000U;
    return 5000U << attempt; /* 5,10,20,40,80,160 s */
}

/* Uploadable prefix: single seq_epoch (never straddles 65535->0 wrap;
 * remainder peeked again after ACK), <=50, stops before first
 * CRC32-invalid record (never uploaded/skipped/deleted here). */
static inline size_t cloud_segment_len(const sensor_record_t *recs,
                                       size_t count)
{
    if (recs == NULL || count == 0U) return 0U;
    if (count > CLOUD_BATCH_MAX) count = CLOUD_BATCH_MAX;
    uint32_t epoch = sensor_record_get_epoch(&recs[0]);
    size_t n = 0;
    while (n < count && sensor_record_get_epoch(&recs[n]) == epoch &&
           sensor_record_crc32_valid(&recs[n])) {
        n++;
    }
    return n;
}

static inline int cloud_append(char *out, size_t out_len, int pos,
                               const char *fmt, ...)
{
    if (pos < 0 || (size_t)pos >= out_len) return -1;
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(out + pos, out_len - (size_t)pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= out_len - (size_t)pos) return -1;
    return pos + n;
}

/* x10 fixed point -> "26.5" / "-0.5" exactly, no float rounding. */
static inline void cloud_fmt_x10(char *buf, size_t len, int32_t v10)
{
    int32_t a = v10 < 0 ? -v10 : v10;
    snprintf(buf, len, "%s%ld.%ld", v10 < 0 ? "-" : "",
             (long)(a / 10), (long)(a % 10));
}

/* JSON v1 body for one segment. Deterministic (same segment -> same
 * bytes/batch_id) so lost-ACK retransmit is idempotent. Invalid
 * values -> null. Returns length or -1. */
static inline int cloud_batch_build_json(const sensor_record_t *recs,
                                         size_t count,
                                         const char *device_id,
                                         char *out, size_t out_len)
{
    if (recs == NULL || count == 0U || count > CLOUD_BATCH_MAX ||
        device_id == NULL || device_id[0] == '\0' || out == NULL ||
        out_len == 0U) {
        return -1;
    }
    uint32_t epoch = sensor_record_get_epoch(&recs[0]);
    int pos = cloud_append(
        out, out_len, 0,
        "{\"schema_version\":%u,\"device_id\":\"%s\","
        "\"batch_id\":\"%s-%lu-%u-%u\",\"seq_epoch\":%lu,"
        "\"seq_from\":%u,\"seq_to\":%u,\"record_count\":%u,\"records\":[",
        CLOUD_SCHEMA_VERSION, device_id, device_id,
        (unsigned long)epoch, (unsigned)recs[0].seq_id,
        (unsigned)recs[count - 1U].seq_id, (unsigned long)epoch,
        (unsigned)recs[0].seq_id, (unsigned)recs[count - 1U].seq_id,
        (unsigned)count);
    for (size_t i = 0; i < count && pos >= 0; i++) {
        const sensor_record_t *r = &recs[i];
        char temp[16], humi[16], voc[8], nox[8], peak[8];
        if (r->temperature == INVALID_TEMP_VALUE) strcpy(temp, "null");
        else cloud_fmt_x10(temp, sizeof(temp), r->temperature);
        if (r->humidity == INVALID_HUMI_VALUE) strcpy(humi, "null");
        else cloud_fmt_x10(humi, sizeof(humi), r->humidity);
        if (r->voc_index == INVALID_VOC_VALUE) strcpy(voc, "null");
        else snprintf(voc, sizeof(voc), "%u", (unsigned)r->voc_index);
        if (r->nox_index == INVALID_NOX_VALUE) strcpy(nox, "null");
        else snprintf(nox, sizeof(nox), "%u", (unsigned)r->nox_index);
        if (r->peak_voc == INVALID_VOC_VALUE) strcpy(peak, "null");
        else snprintf(peak, sizeof(peak), "%u", (unsigned)r->peak_voc);
        pos = cloud_append(
            out, out_len, pos,
            "%s{\"seq_id\":%u,\"timestamp\":%lu,\"temperature_c\":%s,"
            "\"humidity_rh\":%s,\"lux\":%lu,\"voc_index\":%s,"
            "\"nox_index\":%s,\"peak_voc\":%s,\"status_flags\":%u}",
            i ? "," : "", (unsigned)r->seq_id,
            (unsigned long)r->timestamp, temp, humi,
            (unsigned long)r->lux, voc, nox, peak,
            (unsigned)r->status_flags);
    }
    if (pos >= 0) pos = cloud_append(out, out_len, pos, "]}");
    return pos;
}

typedef struct {
    uint32_t accepted_from;
    uint32_t accepted_to;
    uint32_t accepted_count;
} cloud_ack_t;

/* Parse one unsigned JSON field; exactly one occurrence, digits only. */
static inline bool cloud_json_u32(const char *body, const char *key,
                                  uint32_t *out, bool *present)
{
    *present = false;
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(body, pat);
    if (p == NULL) return true; /* absent is not malformed */
    if (strstr(p + strlen(pat), pat) != NULL) return false; /* duplicate */
    *present = true;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return false; /* no sign/float/string */
    uint32_t v = 0;
    while (*p >= '0' && *p <= '9') {
        uint32_t d = (uint32_t)(*p - '0');
        if (v > (UINT32_MAX - d) / 10U) return false;
        v = v * 10U + d;
        p++;
    }
    if (*p == '.' || *p == 'e' || *p == 'E') return false;
    *out = v;
    return true;
}

static inline bool cloud_ack_parse(const char *body, cloud_ack_t *ack)
{
    if (body == NULL || ack == NULL) return false;
    bool pf = false, pt = false, pc = false, ps = false;
    uint32_t schema = 0;
    if (!cloud_json_u32(body, "accepted_from", &ack->accepted_from, &pf) ||
        !cloud_json_u32(body, "accepted_to", &ack->accepted_to, &pt) ||
        !cloud_json_u32(body, "accepted_count", &ack->accepted_count, &pc) ||
        !cloud_json_u32(body, "schema_version", &schema, &ps)) {
        return false;
    }
    if (!pf || !pt || !pc) return false; /* missing = unconfirmed */
    if (ps && schema != CLOUD_SCHEMA_VERSION) return false;
    if (ack->accepted_from > 65535U || ack->accepted_to > 65535U ||
        ack->accepted_count > CLOUD_BATCH_MAX) {
        return false;
    }
    return true;
}

typedef enum {
    CLOUD_ACK_FULL = 0,     /* whole segment accepted */
    CLOUD_ACK_PARTIAL,      /* contiguous prefix accepted, rest retained */
    CLOUD_ACK_UNCONFIRMED,  /* 2xx but ACK missing/invalid/non-prefix */
    CLOUD_ACK_AUTH,         /* 401/403: Token rejected, retain + backoff */
    CLOUD_ACK_HTTP_ERROR,   /* other non-2xx, retain + backoff */
    CLOUD_ACK_TRANSPORT,    /* no HTTP response (ACK may be lost) */
} cloud_ack_result_t;

/* How many records may advance: only a contiguous prefix ACK
 * (from==first seq, to==records[k-1].seq, count==k) advances k;
 * anything else advances 0. Single gate before deleting/marking. */
static inline cloud_ack_result_t cloud_ack_evaluate(
    int http_status, const char *body, const sensor_record_t *recs,
    size_t count, size_t *out_accepted)
{
    if (out_accepted != NULL) *out_accepted = 0U;
    if (http_status <= 0) return CLOUD_ACK_TRANSPORT;
    if (http_status == 401 || http_status == 403) return CLOUD_ACK_AUTH;
    if (http_status < 200 || http_status >= 300) {
        return CLOUD_ACK_HTTP_ERROR;
    }
    cloud_ack_t ack;
    if (recs == NULL || count == 0U || !cloud_ack_parse(body, &ack) ||
        ack.accepted_count == 0U || ack.accepted_count > count ||
        ack.accepted_from != (uint32_t)recs[0].seq_id ||
        ack.accepted_to !=
            (uint32_t)recs[ack.accepted_count - 1U].seq_id) {
        return CLOUD_ACK_UNCONFIRMED;
    }
    /* Prefix must also be seq-contiguous within the epoch. */
    for (uint32_t i = 1; i < ack.accepted_count; i++) {
        if ((uint32_t)recs[i].seq_id !=
            (uint32_t)recs[i - 1U].seq_id + 1U) {
            return CLOUD_ACK_UNCONFIRMED;
        }
    }
    if (out_accepted != NULL) *out_accepted = ack.accepted_count;
    return ack.accepted_count == count ? CLOUD_ACK_FULL : CLOUD_ACK_PARTIAL;
}

typedef enum {
    CLOUD_HEALTH_OK = 0,
    CLOUD_HEALTH_AUTH,
    CLOUD_HEALTH_NOT_DEPLOYED, /* 404: endpoint absent */
    CLOUD_HEALTH_PROTOCOL,     /* 200 but schema missing/wrong */
    CLOUD_HEALTH_HTTP_ERROR,
    CLOUD_HEALTH_TRANSPORT,
} cloud_health_result_t;

static inline cloud_health_result_t cloud_health_evaluate(int http_status,
                                                          const char *body)
{
    if (http_status <= 0) return CLOUD_HEALTH_TRANSPORT;
    if (http_status == 401 || http_status == 403) return CLOUD_HEALTH_AUTH;
    if (http_status == 404) return CLOUD_HEALTH_NOT_DEPLOYED;
    if (http_status < 200 || http_status >= 300) {
        return CLOUD_HEALTH_HTTP_ERROR;
    }
    uint32_t schema = 0;
    bool present = false;
    if (body == NULL ||
        !cloud_json_u32(body, "schema_version", &schema, &present) ||
        !present || schema != CLOUD_SCHEMA_VERSION) {
        return CLOUD_HEALTH_PROTOCOL;
    }
    return CLOUD_HEALTH_OK;
}
#ifdef __cplusplus
}
#endif
