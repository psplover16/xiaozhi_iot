#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-06-03 pure decisions (host-testable): NTP server selection, POSIX
 * TZ string, synced-epoch plausibility. The configured server is
 * always primary (Web setting, default time.stdtime.gov.tw) with
 * pool.ntp.org as fallback; never a hard-coded server ignoring the
 * setting. Default timezone_offset +8 renders as POSIX "UTC-8"
 * (POSIX sign is inverted: UTC-8 means UTC+8 local time). */
#define TIME_SYNC_DEFAULT_SERVER  "time.stdtime.gov.tw"
#define TIME_SYNC_FALLBACK_SERVER "pool.ntp.org"
#define TIME_SYNC_EPOCH_MIN       1704067200LL /* 2024-01-01 UTC */

typedef struct {
    const char *primary;
    const char *fallback;
} time_sync_servers_t;

static inline time_sync_servers_t time_sync_select_servers(
    const char *configured)
{
    time_sync_servers_t s;
    s.primary = (configured != NULL && configured[0] != '\0')
                    ? configured : TIME_SYNC_DEFAULT_SERVER;
    s.fallback = strcmp(s.primary, TIME_SYNC_FALLBACK_SERVER) == 0
                     ? TIME_SYNC_DEFAULT_SERVER
                     : TIME_SYNC_FALLBACK_SERVER;
    return s;
}

/* offset hours east of UTC (-12..14, Web-validated; clamped here). */
static inline int time_sync_format_tz(int8_t offset_hours, char *out,
                                      size_t out_len)
{
    if (out == NULL || out_len == 0U) return -1;
    int off = offset_hours;
    if (off < -12) off = -12;
    if (off > 14) off = 14;
    return snprintf(out, out_len, "UTC%+d", -off);
}

static inline bool time_sync_epoch_plausible(int64_t epoch)
{
    return epoch >= TIME_SYNC_EPOCH_MIN;
}
#ifdef __cplusplus
}
#endif
