/**
 * @file web_validate.c
 * @brief T-05-03/G-10: backend validation of every Web-configurable
 *        field. The form parser (web_form.c) already rejects malformed
 *        submissions; this is the second gate over the candidate
 *        sys_config_t so no other caller can persist an out-of-range
 *        config through the Web path. Ranges mirror web_form.c and
 *        sys_config_sanitize() clamps (Web is stricter: reject, not
 *        silently clamp). Token/password values are never logged or
 *        echoed in error messages.
 */
#include "net_manager_priv.h"
#include "web_config_core.h"
#include <string.h>

static size_t bounded_strlen(const char *s, size_t max_len)
{
    size_t i = 0;
    while (i < max_len && s[i] != '\0') i++;
    return i;
}

static esp_err_t fail(char *err_msg, size_t err_len, const char *msg)
{
    if (err_msg != NULL && err_len > 0U) {
        strncpy(err_msg, msg, err_len - 1U);
        err_msg[err_len - 1U] = '\0';
    }
    return ESP_ERR_INVALID_ARG;
}

#define CHECK(cond, msg) do { if (!(cond)) return fail(err_msg, err_len, msg); } while (0)

esp_err_t web_config_validate(const sys_config_t *cfg, char *err_msg,
                              size_t err_len)
{
    if (cfg == NULL) return fail(err_msg, err_len, "Config pointer is NULL");
    CHECK(bounded_strlen(cfg->wifi_ssid, sizeof(cfg->wifi_ssid)) <
              sizeof(cfg->wifi_ssid),
          "wifi_ssid exceeds 31 chars");
    size_t pass_len = bounded_strlen(cfg->wifi_pass, sizeof(cfg->wifi_pass));
    CHECK(pass_len < sizeof(cfg->wifi_pass) &&
              (pass_len == 0U || pass_len >= 8U),
          "wifi_pass must be empty or 8~63 chars");
    CHECK(bounded_strlen(cfg->server_url, sizeof(cfg->server_url)) <
              sizeof(cfg->server_url),
          "server_url exceeds 127 chars");
    /* G-10: only http/https. ws/wss were previously accepted here but
     * upload/voice never supported them; reject explicitly at save. */
    CHECK(web_base_url_valid(cfg->server_url),
          "server_url must be empty or http:// / https:// with a host");
    CHECK(bounded_strlen(cfg->cloud_token, sizeof(cfg->cloud_token)) <
              sizeof(cfg->cloud_token),
          "cloud_token exceeds 127 chars");
    CHECK(web_token_charset_valid(cfg->cloud_token),
          "cloud_token must be printable ASCII without spaces");
    CHECK(bounded_strlen(cfg->ntp_server, sizeof(cfg->ntp_server)) <
              sizeof(cfg->ntp_server) &&
              web_hostname_valid(cfg->ntp_server),
          "ntp_server must be a valid hostname");
    CHECK(cfg->timezone_offset >= -12 && cfg->timezone_offset <= 14,
          "timezone_offset must be -12~14");
    CHECK(cfg->sht41_interval_sec >= 5U && cfg->sht41_interval_sec <= 3600U,
          "sht41_interval_sec must be 5~3600");
    /* SGP41 interval is not validated as user input: web_form_apply and
     * sys_config_sanitize both force it to 1 s (readonly, tamper-proof). */
    CHECK(cfg->gy30_interval_sec >= 5U && cfg->gy30_interval_sec <= 3600U,
          "gy30_interval_sec must be 5~3600");
    CHECK(cfg->log_interval_sec >= 10U && cfg->log_interval_sec <= 3600U,
          "log_interval_sec must be 10~3600");
    CHECK(cfg->sample_interval_sec >= 5U &&
              cfg->sample_interval_sec <= 3600U,
          "sample_interval_sec must be 5~3600");
    CHECK(cfg->psram_window_hours >= 1U && cfg->psram_window_hours <= 24U,
          "psram_window_hours must be 1~24");
    CHECK(cfg->eeprom_warn_pct >= 50U && cfg->eeprom_warn_pct <= 95U,
          "eeprom_warn_pct must be 50~95");
    CHECK(cfg->sd_sync_action == SD_SYNC_ACTION_DELETE ||
              cfg->sd_sync_action == SD_SYNC_ACTION_KEEP,
          "sd_sync_action must be 0 (delete) or 1 (keep)");
    CHECK(cfg->sd_warn_free_mb >= SYS_CONFIG_SD_WARN_FREE_MB_MIN &&
              cfg->sd_warn_free_mb <= SYS_CONFIG_SD_WARN_FREE_MB_MAX,
          "sd_warn_free_mb must be 50~1000");
    CHECK(cfg->system_volume <= 100U, "system_volume must be 0~100");
    CHECK(cfg->record_max_minutes >= 1U && cfg->record_max_minutes <= 120U,
          "record_max_minutes must be 1~120");
    CHECK(cfg->sgp41_voc_warn >= 1U && cfg->sgp41_voc_warn <= 500U &&
              cfg->sgp41_nox_warn >= 1U && cfg->sgp41_nox_warn <= 500U,
          "sgp41 warn thresholds must be 1~500");
    CHECK(cfg->sgp41_warn_cooldown_min <= 1440U,
          "sgp41_warn_cooldown_min must be 0~1440");
    /* Boolean fields are 0/1 only (second gate for non-form callers;
     * sanitize() would normalize, Web path rejects instead). */
    CHECK(cfg->cloud_enabled <= 1U && cfg->wifi_enabled <= 1U &&
              cfg->auto_dimming_en <= 1U &&
              cfg->sgp41_warn_sound_en <= 1U,
          "boolean fields must be 0 or 1");
    if (err_msg != NULL && err_len > 0U) {
        strncpy(err_msg, "OK", err_len - 1U);
        err_msg[err_len - 1U] = '\0';
    }
    return ESP_OK;
}
