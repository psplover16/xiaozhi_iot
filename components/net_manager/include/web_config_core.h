#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-05-03: pure Web-form helpers (host-testable, no ESP-IDF).
 * Strict parsing: a present-but-malformed field is an error, never a
 * silent strtoul() truncation. Secrets are handled by web_form.c and
 * are never echoed by any builder here. */

/* Parse unsigned decimal, digits only (no sign/space/empty), bounded. */
static inline bool web_parse_u32_strict(const char *s, uint32_t lo,
                                        uint32_t hi, uint32_t *out)
{
    if (s == NULL || s[0] == '\0' || out == NULL) return false;
    uint32_t v = 0;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        uint32_t d = (uint32_t)(*p - '0');
        if (v > (UINT32_MAX - d) / 10U) return false; /* overflow */
        v = v * 10U + d;
    }
    if (v < lo || v > hi) return false;
    *out = v;
    return true;
}

/* Parse signed decimal in [lo,hi] (timezone offset). */
static inline bool web_parse_i32_strict(const char *s, int32_t lo,
                                        int32_t hi, int32_t *out)
{
    if (s == NULL || out == NULL) return false;
    bool neg = (s[0] == '-');
    uint32_t mag = 0;
    if (!web_parse_u32_strict(s + (neg ? 1 : 0), 0, 100000U, &mag)) {
        return false;
    }
    int32_t v = neg ? -(int32_t)mag : (int32_t)mag;
    if (v < lo || v > hi) return false;
    *out = v;
    return true;
}

/* Boolean form value: 1/0/true/false/on/off (case-sensitive, UI sends 1/0). */
static inline bool web_parse_bool_strict(const char *s, bool *out)
{
    if (s == NULL || out == NULL) return false;
    if (strcmp(s, "1") == 0 || strcmp(s, "true") == 0 ||
        strcmp(s, "on") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "0") == 0 || strcmp(s, "false") == 0 ||
        strcmp(s, "off") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static inline bool web_is_host_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
}

/* API Base URL (G-06A/G-10): empty = cloud unconfigured (allowed, no
 * upload). Otherwise only http:// or https:// with a non-empty host,
 * optional :port and /path. ws/wss are explicitly rejected: upload and
 * voice only speak HTTP, so accepting them would fake a working config.
 * Userinfo (@), query (?) and fragment (#) are rejected. */
static inline bool web_base_url_valid(const char *url)
{
    if (url == NULL) return false;
    if (url[0] == '\0') return true;
    const char *p;
    if (strncmp(url, "http://", 7) == 0) {
        p = url + 7;
    } else if (strncmp(url, "https://", 8) == 0) {
        p = url + 8;
    } else {
        return false;
    }
    /* Host: starts/ends alphanumeric, contains at least one alnum;
     * rejects ".", "-.-", ".." style hosts. IPv6 literals unsupported. */
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= '0' && *p <= '9'))) return false;
    while (web_is_host_char(*p)) p++;
    char last = p[-1];
    if (!((last >= 'a' && last <= 'z') || (last >= 'A' && last <= 'Z') ||
          (last >= '0' && last <= '9'))) return false;
    if (*p == ':') { /* port: 1~65535 */
        p++;
        int digits = 0;
        unsigned port = 0;
        while (*p >= '0' && *p <= '9') {
            port = port * 10U + (unsigned)(*p - '0');
            p++; digits++;
            if (digits > 5 || port > 65535U) return false;
        }
        if (digits == 0 || port == 0U) return false;
    }
    if (*p == '/') { /* path: printable, no space/?/#/@ */
        for (; *p != '\0'; p++) {
            unsigned char c = (unsigned char)*p;
            if (c <= 0x20U || c >= 0x7FU || c == '?' || c == '#' ||
                c == '@') {
                return false;
            }
        }
        return true;
    }
    return *p == '\0';
}

/* NTP hostname: non-empty, host chars only, <=63 (field size checked
 * by caller against sys_config_t). */
static inline bool web_hostname_valid(const char *s)
{
    if (s == NULL || s[0] == '\0') return false;
    for (const char *p = s; *p != '\0'; p++) {
        if (!web_is_host_char(*p)) return false;
    }
    return true;
}

/* Token must be safe in an Authorization: Bearer header: printable
 * ASCII without spaces. Empty = not configured (allowed). */
static inline bool web_token_charset_valid(const char *s)
{
    if (s == NULL) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p <= 0x20U || *p >= 0x7FU) return false;
    }
    return true;
}

/* ---- T-05-04: secret masking --------------------------------------
 * /config returns only has_pass/has_token. On submit: absent/empty/
 * mask (all '*', >=4) -> keep; clear flag alone -> erase; other value
 * -> overwrite; clear+new -> ambiguous, reject. A real secret of
 * >=4 asterisks only cannot be set via Web (indistinguishable). */
typedef enum {
    WEB_SECRET_KEEP = 0,
    WEB_SECRET_CLEAR,
    WEB_SECRET_SET,
    WEB_SECRET_AMBIGUOUS,
} web_secret_action_t;

static inline bool web_secret_is_mask(const char *s)
{
    if (s == NULL) return false;
    size_t n = 0;
    for (const char *p = s; *p != '\0'; p++, n++) {
        if (*p != '*') return false;
    }
    return n >= 4U;
}

static inline web_secret_action_t web_secret_decide(bool present,
                                                    const char *value,
                                                    bool clear_flag)
{
    bool has_new = present && value != NULL && value[0] != '\0' &&
                   !web_secret_is_mask(value);
    if (clear_flag && has_new) return WEB_SECRET_AMBIGUOUS;
    if (clear_flag) return WEB_SECRET_CLEAR;
    return has_new ? WEB_SECRET_SET : WEB_SECRET_KEEP;
}

/* JSON string escape (quotes/backslash/control chars dropped). */
static inline void web_json_escape(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0U) return;
    if (src == NULL) { dst[0] = '\0'; return; }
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

/* Extract one application/x-www-form-urlencoded field (URL-decoded).
 * Returns false when absent. Overlong values are truncated to out_len;
 * callers that must reject overlong input check the raw length via
 * web_form_field_raw_len() first (web_form.c does for strings). */
static inline size_t web_form_field_raw_len(const char *body, const char *key)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p != NULL && *p != '\0') {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1U;
            const char *amp = strchr(v, '&');
            return amp ? (size_t)(amp - v) : strlen(v);
        }
        const char *next = strchr(p, '&');
        p = next ? next + 1U : NULL;
    }
    return (size_t)-1; /* absent */
}

/* G-10: encoded NUL (%00) would silently truncate the decoded C
 * string; reject it and any decoded control char. UTF-8 allowed. */
static inline bool web_form_value_has_control(const char *body,
                                              const char *key)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p != NULL && *p != '\0') {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1U;
            const char *amp = strchr(v, '&');
            size_t raw_len = amp ? (size_t)(amp - v) : strlen(v);
            for (size_t i = 0; i < raw_len; i++) {
                unsigned char c = (unsigned char)v[i];
                if (c == '%' && i + 2U < raw_len) {
                    int val = 0; bool ok = true;
                    for (int j = 1; j <= 2; j++) {
                        char h = v[i + (size_t)j]; val <<= 4;
                        if (h >= '0' && h <= '9') val |= h - '0';
                        else if (h >= 'a' && h <= 'f') val |= h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') val |= h - 'A' + 10;
                        else ok = false;
                    }
                    if (ok) {
                        if (val < 0x20 || val == 0x7F) return true;
                        i += 2U;
                        continue;
                    }
                }
                if (c < 0x20U || c == 0x7FU) return true;
            }
            return false;
        }
        const char *next = strchr(p, '&');
        p = next ? next + 1U : NULL;
    }
    return false;
}

static inline bool web_form_extract(const char *body, const char *key,
                                    char *out_val, size_t out_len)
{
    if (body == NULL || key == NULL || out_val == NULL || out_len == 0U) {
        return false;
    }
    size_t klen = strlen(key);
    const char *p = body;
    while (p != NULL && *p != '\0') {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1U;
            const char *amp = strchr(v, '&');
            size_t raw_len = amp ? (size_t)(amp - v) : strlen(v);
            size_t di = 0;
            for (size_t si = 0; si < raw_len && (di + 1U) < out_len; si++) {
                char c = v[si];
                if (c == '+') {
                    out_val[di++] = ' ';
                } else if (c == '%' && si + 2U < raw_len) {
                    char hex[3] = {v[si + 1U], v[si + 2U], '\0'};
                    /* manual hex: strtol would accept leading spaces */
                    int val = 0;
                    bool ok = true;
                    for (int i = 0; i < 2; i++) {
                        char h = hex[i];
                        val <<= 4;
                        if (h >= '0' && h <= '9') val |= h - '0';
                        else if (h >= 'a' && h <= 'f') val |= h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') val |= h - 'A' + 10;
                        else ok = false;
                    }
                    if (ok) { out_val[di++] = (char)val; si += 2U; }
                    else out_val[di++] = c;
                } else {
                    out_val[di++] = c;
                }
            }
            out_val[di] = '\0';
            return true;
        }
        const char *next = strchr(p, '&');
        p = next ? next + 1U : NULL;
    }
    return false;
}
#ifdef __cplusplus
}
#endif
