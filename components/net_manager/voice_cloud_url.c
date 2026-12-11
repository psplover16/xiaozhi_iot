/* G-11 自 voice_cloud.c 拆出：端點/串流標頭組裝純邏輯。 */
#include "net_manager_priv.h"
#include <stdio.h>
#include <string.h>

esp_err_t voice_cloud_build_endpoint(const char *base_url, const char *subpath,
                                     char *out_url, size_t out_len)
{
    if (base_url == NULL || subpath == NULL || out_url == NULL || out_len == 0U) {
        return ESP_ERR_INVALID_ARG;
    }

    bool valid_scheme = (strncmp(base_url, "http://", 7) == 0) ||
                        (strncmp(base_url, "https://", 8) == 0);
    if (!valid_scheme) {
        return ESP_ERR_INVALID_ARG;
    }

    size_t blen = strlen(base_url);
    while (blen > 0U && base_url[blen - 1U] == '/') {
        blen--;
    }

    int written = (subpath[0] == '/')
                      ? snprintf(out_url, out_len, "%.*s%s", (int)blen, base_url, subpath)
                      : snprintf(out_url, out_len, "%.*s/%s", (int)blen, base_url, subpath);

    if (written < 0 || (size_t)written >= out_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t voice_cloud_format_stream_headers(uint32_t sample_rate_hz,
                                            char *out_rate, size_t rate_len,
                                            char *out_channels, size_t ch_len,
                                            char *out_bits, size_t bits_len)
{
    if (sample_rate_hz == 0U || out_rate == NULL || out_channels == NULL || out_bits == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (rate_len < 8U || ch_len < 4U || bits_len < 4U) {
        return ESP_ERR_INVALID_SIZE;
    }
    snprintf(out_rate, rate_len, "%lu", (unsigned long)sample_rate_hz);
    snprintf(out_channels, ch_len, "%u", (unsigned)VOICE_CLOUD_CHANNELS);
    snprintf(out_bits, bits_len, "16");
    return ESP_OK;
}
