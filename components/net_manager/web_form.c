/**
 * @file web_form.c
 * @brief T-05-03: /save form -> sys_config_t candidate, and the
 *        /config JSON builder. Pure logic over the candidate copy:
 *        no NVS, no HTTP, no logging of secret values. The caller
 *        validates (web_config_validate), persists via
 *        net_mgr_save_config (sanitize + CRC32 + NVS) and only then
 *        closes the AP (T-05-02). On error the candidate may be
 *        partially modified and must be discarded by the caller.
 *        Absent field = keep current value; present field must parse
 *        strictly or the whole save is rejected.
 */
#include "net_manager.h"
#include "web_config_core.h"
#include <stdio.h>
#include <string.h>

static esp_err_t fail(char *err, size_t err_len, const char *msg)
{
    if (err != NULL && err_len > 0U) {
        strncpy(err, msg, err_len - 1U);
        err[err_len - 1U] = '\0';
    }
    return ESP_ERR_INVALID_ARG;
}

/* String field: reject (not truncate) values longer than the target. */
static esp_err_t apply_str(const char *body, const char *key, char *dst,
                           size_t dst_size, char *err, size_t err_len)
{
    char val[256];
    if (!web_form_extract(body, key, val, sizeof(val))) return ESP_OK;
    if (web_form_value_has_control(body, key)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s contains control characters", key);
        return fail(err, err_len, msg);
    }
    if (strlen(val) >= dst_size) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s exceeds %u chars", key,
                 (unsigned)(dst_size - 1U));
        return fail(err, err_len, msg);
    }
    memcpy(dst, val, strlen(val) + 1U);
    return ESP_OK;
}

/* Secret field (T-05-04): empty/mask submission keeps the stored
 * secret (the UI never receives it back, so it cannot resubmit it);
 * the explicit clear_* flag erases it; a new value overwrites.
 * Clearing memsets the whole field so no residue reaches NVS. */
static esp_err_t apply_secret(const char *body, const char *key,
                              const char *clear_key, char *dst,
                              size_t dst_size, char *err, size_t err_len)
{
    char val[256];
    bool present = web_form_extract(body, key, val, sizeof(val));
    if (present && web_form_value_has_control(body, key)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s contains control characters", key);
        return fail(err, err_len, msg);
    }
    char clear_val[16];
    bool clear_flag = false;
    if (web_form_extract(body, clear_key, clear_val, sizeof(clear_val)) &&
        (web_form_field_raw_len(body, clear_key) >= sizeof(clear_val) ||
         !web_parse_bool_strict(clear_val, &clear_flag))) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s must be 0 or 1", clear_key);
        return fail(err, err_len, msg);
    }
    switch (web_secret_decide(present, present ? val : NULL, clear_flag)) {
    case WEB_SECRET_KEEP:
        return ESP_OK;
    case WEB_SECRET_CLEAR:
        memset(dst, 0, dst_size);
        return ESP_OK;
    case WEB_SECRET_AMBIGUOUS: {
        char msg[80];
        snprintf(msg, sizeof(msg),
                 "%s: clear flag and new value are mutually exclusive", key);
        return fail(err, err_len, msg);
    }
    case WEB_SECRET_SET:
    default:
        break;
    }
    if (strlen(val) >= dst_size) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s exceeds %u chars", key,
                 (unsigned)(dst_size - 1U));
        return fail(err, err_len, msg);
    }
    memset(dst, 0, dst_size); /* scrub tail of any previous secret */
    memcpy(dst, val, strlen(val) + 1U);
    return ESP_OK;
}

static esp_err_t apply_u16(const char *body, const char *key, uint32_t lo,
                           uint32_t hi, uint16_t *dst, char *err,
                           size_t err_len)
{
    char val[32];
    if (!web_form_extract(body, key, val, sizeof(val))) return ESP_OK;
    if (web_form_field_raw_len(body, key) >= sizeof(val)) {
        char msg[64]; /* overlong: reject, never parse a truncated value */
        snprintf(msg, sizeof(msg), "%s value too long", key);
        return fail(err, err_len, msg);
    }
    uint32_t v = 0;
    if (!web_parse_u32_strict(val, lo, hi, &v)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s must be %lu~%lu", key,
                 (unsigned long)lo, (unsigned long)hi);
        return fail(err, err_len, msg);
    }
    *dst = (uint16_t)v;
    return ESP_OK;
}

/* sys_config_t is packed: never take addresses of its members.
 * These macros parse into a local then assign to the packed field. */
#define APPLY_U16(key, lo, hi, field)                                     \
    do {                                                                  \
        uint16_t _tmp = (field);                                          \
        TRY(apply_u16(body, key, lo, hi, &_tmp, err, err_len));           \
        (field) = _tmp;                                                   \
    } while (0)
#define APPLY_U8(key, lo, hi, field)                                      \
    do {                                                                  \
        uint16_t _tmp = (field);                                          \
        TRY(apply_u16(body, key, lo, hi, &_tmp, err, err_len));           \
        (field) = (uint8_t)_tmp;                                          \
    } while (0)
#define APPLY_BOOL(key, field)                                            \
    do {                                                                  \
        uint8_t _tmp = (field);                                           \
        TRY(apply_bool(body, key, &_tmp, err, err_len));                  \
        (field) = _tmp;                                                   \
    } while (0)

static esp_err_t apply_bool(const char *body, const char *key, uint8_t *dst,
                            char *err, size_t err_len)
{
    char val[16];
    if (!web_form_extract(body, key, val, sizeof(val))) return ESP_OK;
    if (web_form_field_raw_len(body, key) >= sizeof(val)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s value too long", key);
        return fail(err, err_len, msg);
    }
    bool b = false;
    if (!web_parse_bool_strict(val, &b)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "%s must be 0 or 1", key);
        return fail(err, err_len, msg);
    }
    *dst = b ? 1U : 0U;
    return ESP_OK;
}

#define TRY(expr) do { esp_err_t _e = (expr); if (_e != ESP_OK) return _e; } while (0)

esp_err_t web_form_apply(const char *body, sys_config_t *cfg,
                         char *err, size_t err_len)
{
    if (body == NULL || cfg == NULL) {
        return fail(err, err_len, "Invalid form body");
    }
    TRY(apply_str(body, "wifi_ssid", cfg->wifi_ssid,
                  sizeof(cfg->wifi_ssid), err, err_len));
    TRY(apply_secret(body, "wifi_pass", "clear_wifi_pass", cfg->wifi_pass,
                     sizeof(cfg->wifi_pass), err, err_len));
    TRY(apply_str(body, "server_url", cfg->server_url,
                  sizeof(cfg->server_url), err, err_len));
    /* Normalize Base URL: strip trailing '/' so G-06A can append
     * "/v1/..." without producing a double slash. */
    size_t url_len = strlen(cfg->server_url);
    while (url_len > 0U && cfg->server_url[url_len - 1U] == '/') {
        cfg->server_url[--url_len] = '\0';
    }
    TRY(apply_secret(body, "cloud_token", "clear_token", cfg->cloud_token,
                     sizeof(cfg->cloud_token), err, err_len));
    APPLY_BOOL("cloud_enabled", cfg->cloud_enabled);
    APPLY_BOOL("wifi_enabled", cfg->wifi_enabled);
    TRY(apply_str(body, "ntp_server", cfg->ntp_server,
                  sizeof(cfg->ntp_server), err, err_len));
    {
        char val[16];
        if (web_form_extract(body, "timezone_offset", val, sizeof(val))) {
            int32_t tz = 0;
            if (web_form_field_raw_len(body, "timezone_offset") >=
                    sizeof(val) ||
                !web_parse_i32_strict(val, -12, 14, &tz)) {
                return fail(err, err_len, "timezone_offset must be -12~14");
            }
            cfg->timezone_offset = (int8_t)tz;
        }
    }
    /* Legacy sample_interval_sec aliases SHT41; explicit SHT41 wins. */
    APPLY_U16("sample_interval_sec", 5, 3600, cfg->sht41_interval_sec);
    APPLY_U16("sht41_interval_sec", 5, 3600, cfg->sht41_interval_sec);
    /* sgp41_interval_sec is readonly in the UI and forced here: any
     * submitted (tampered) value is ignored, Gas Index needs 1 s. */
    cfg->sgp41_interval_sec = SYS_CONFIG_DEFAULT_SGP41_SEC;
    APPLY_U16("gy30_interval_sec", 5, 3600, cfg->gy30_interval_sec);
    APPLY_U16("log_interval_sec", 10, 3600, cfg->log_interval_sec);
    APPLY_U8("eeprom_warn_pct", 50, 95, cfg->eeprom_warn_pct);
    APPLY_U8("sd_sync_action", 0, 1, cfg->sd_sync_action);
    APPLY_U16("sd_warn_free_mb", SYS_CONFIG_SD_WARN_FREE_MB_MIN,
              SYS_CONFIG_SD_WARN_FREE_MB_MAX, cfg->sd_warn_free_mb);
    APPLY_U8("system_volume", 0, 100, cfg->system_volume);
    APPLY_U16("record_max_minutes", 1, 120, cfg->record_max_minutes);
    APPLY_BOOL("auto_dimming_en", cfg->auto_dimming_en);
    APPLY_U16("sgp41_voc_warn", 1, 500, cfg->sgp41_voc_warn);
    APPLY_U16("sgp41_nox_warn", 1, 500, cfg->sgp41_nox_warn);
    APPLY_BOOL("sgp41_warn_sound_en", cfg->sgp41_warn_sound_en);
    APPLY_U16("sgp41_warn_cooldown_min", 0, 1440,
              cfg->sgp41_warn_cooldown_min);
    APPLY_U8("psram_window_hours", 1, 24, cfg->psram_window_hours);
    cfg->sample_interval_sec = cfg->sht41_interval_sec;
    if (err != NULL && err_len > 0U) {
        strncpy(err, "OK", err_len - 1U);
        err[err_len - 1U] = '\0';
    }
    return ESP_OK;
}

/* /config JSON: every non-secret field; Wi-Fi password and Token are
 * represented only by has_pass/has_token (T-05-04). Returns length
 * written, or -1 if the buffer is too small. */
int web_config_build_json(const sys_config_t *cfg, const char *device_id,
                          char *out, size_t out_len)
{
    if (cfg == NULL || out == NULL || out_len == 0U) return -1;
    char esc_ssid[64], esc_url[256], esc_ntp[128], esc_dev[32];
    web_json_escape(esc_dev, sizeof(esc_dev),
                    device_id != NULL ? device_id : "");
    web_json_escape(esc_ssid, sizeof(esc_ssid), cfg->wifi_ssid);
    web_json_escape(esc_url, sizeof(esc_url), cfg->server_url);
    web_json_escape(esc_ntp, sizeof(esc_ntp), cfg->ntp_server);
    int n = snprintf(
        out, out_len,
        "{\"device_id\":\"%s\",\"wifi_ssid\":\"%s\",\"has_pass\":%s,"
        "\"server_url\":\"%s\","
        "\"has_token\":%s,\"cloud_enabled\":%s,\"wifi_enabled\":%s,"
        "\"ntp_server\":\"%s\",\"timezone_offset\":%d,"
        "\"sht41_interval_sec\":%u,\"sgp41_interval_sec\":1,"
        "\"gy30_interval_sec\":%u,\"log_interval_sec\":%u,"
        "\"sample_interval_sec\":%u,\"psram_window_hours\":%u,"
        "\"eeprom_warn_pct\":%u,\"sd_sync_action\":%u,"
        "\"sd_warn_free_mb\":%u,\"system_volume\":%u,"
        "\"record_max_minutes\":%u,\"auto_dimming_en\":%s,"
        "\"sgp41_voc_warn\":%u,\"sgp41_nox_warn\":%u,"
        "\"sgp41_warn_sound_en\":%s,\"sgp41_warn_cooldown_min\":%u}",
        esc_dev, esc_ssid, cfg->wifi_pass[0] ? "true" : "false", esc_url,
        cfg->cloud_token[0] ? "true" : "false",
        cfg->cloud_enabled ? "true" : "false",
        cfg->wifi_enabled ? "true" : "false", esc_ntp,
        (int)cfg->timezone_offset, (unsigned)cfg->sht41_interval_sec,
        (unsigned)cfg->gy30_interval_sec, (unsigned)cfg->log_interval_sec,
        (unsigned)cfg->sample_interval_sec,
        (unsigned)cfg->psram_window_hours, (unsigned)cfg->eeprom_warn_pct,
        (unsigned)cfg->sd_sync_action, (unsigned)cfg->sd_warn_free_mb,
        (unsigned)cfg->system_volume, (unsigned)cfg->record_max_minutes,
        cfg->auto_dimming_en ? "true" : "false",
        (unsigned)cfg->sgp41_voc_warn, (unsigned)cfg->sgp41_nox_warn,
        cfg->sgp41_warn_sound_en ? "true" : "false",
        (unsigned)cfg->sgp41_warn_cooldown_min);
    return (n < 0 || (size_t)n >= out_len) ? -1 : n;
}
