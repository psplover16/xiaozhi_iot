/* G-05 純函式：SD log 檔名/日期判定、檔尾去重。無 ESP 相依，host 可測。 */
#include "sd_media_logger.h"
#include <string.h>

bool sd_log_date_valid(uint32_t d)
{
    uint32_t y = d / 10000U, m = (d / 100U) % 100U, day = d % 100U;
    if (y < 1970U || y > 2100U || m < 1U || m > 12U || day < 1U) return false;
    static const uint8_t dim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    uint32_t max_day = dim[m - 1U];
    if (m == 2U && ((y % 4U == 0U && y % 100U != 0U) || y % 400U == 0U))
        max_day = 29U;
    return day <= max_day;
}

uint32_t sd_log_date_utc8_from_unix(uint32_t unix_ts)
{
    /* civil-from-days（Howard Hinnant 演算法），UTC+8 固定偏移。 */
    int64_t days = (int64_t)((unix_ts + 8U * 3600U) / 86400U);
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint32_t doe = (uint32_t)(z - era * 146097);
    uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    uint32_t mp = (5 * doy + 2) / 153;
    uint32_t d = doy - (153 * mp + 2) / 5 + 1;
    uint32_t m = mp < 10U ? mp + 3U : mp - 9U;
    if (m <= 2U) y++;
    return (uint32_t)y * 10000U + m * 100U + d;
}

static bool parse_date_prefix(const char *name, uint32_t *out_date)
{
    if (name == NULL) return false;
    uint32_t d = 0;
    for (size_t i = 0; i < 8U; i++) {
        if (name[i] < '0' || name[i] > '9') return false;
        d = d * 10U + (uint32_t)(name[i] - '0');
    }
    if (!sd_log_date_valid(d)) return false;
    if (out_date != NULL) *out_date = d;
    return true;
}

bool sd_log_name_parse_bin(const char *name, uint32_t *out_date)
{
    return name != NULL && strlen(name) == 12U &&
           parse_date_prefix(name, out_date) &&
           strcmp(name + 8U, ".bin") == 0;
}

bool sd_log_name_parse_synced(const char *name, uint32_t *out_date,
                              uint32_t *out_suffix)
{
    if (name == NULL || !parse_date_prefix(name, out_date)) return false;
    const char *p = name + 8U;
    uint32_t suffix = 1U; /* YYYYMMDD.synced 視為序號 1（最舊） */
    if (p[0] == '_') {
        suffix = 0;
        p++;
        if (*p < '0' || *p > '9') return false;
        while (*p >= '0' && *p <= '9') {
            suffix = suffix * 10U + (uint32_t)(*p - '0');
            if (suffix > 9999U) return false;
            p++;
        }
        if (suffix < 2U) return false; /* _1 不合法，避免與無序號混淆排序 */
    }
    if (strcmp(p, ".synced") != 0) return false;
    if (out_suffix != NULL) *out_suffix = suffix;
    return true;
}

size_t sd_log_tail_dedup_count(const sensor_record_t *tail, size_t tail_count,
                               const sensor_record_t *incoming, size_t count)
{
    if (tail == NULL || incoming == NULL) return 0U;
    size_t max_k = tail_count < count ? tail_count : count;
    for (size_t k = max_k; k > 0U; k--) {
        if (memcmp(&tail[tail_count - k], incoming,
                   k * sizeof(sensor_record_t)) == 0)
            return k;
    }
    return 0U;
}
