#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Wi-Fi transition retry policy (CODE_REVIEW 2026-12-12): a failed
 * mode transition (set_mode/set_config/start/connect) is retried
 * with exponential backoff instead of being silently swallowed.
 * 1s,2s,4s,8s,16s,30s,30s,30s then give up until the next explicit
 * request (dirty mark / switch / config save resets the budget). */
#define WIFI_RETRY_MAX_ATTEMPTS 8U
#define WIFI_RETRY_BASE_MS      1000LL
#define WIFI_RETRY_CAP_MS       30000LL

typedef struct {
    uint32_t attempts;   /* failures scheduled so far */
    int64_t  due_ms;     /* next retry time, valid when active */
    bool     active;
} wifi_retry_t;

static inline int64_t wifi_retry_delay_ms(uint32_t attempt)
{
    int64_t d = WIFI_RETRY_BASE_MS << (attempt < 5U ? attempt : 5U);
    return d > WIFI_RETRY_CAP_MS ? WIFI_RETRY_CAP_MS : d;
}
/* Record a failure at now_ms. Returns delay until retry, or 0 when
 * the budget is exhausted (caller logs and stops until re-request). */
static inline int64_t wifi_retry_schedule(wifi_retry_t *r, int64_t now_ms)
{
    if (!r || r->attempts >= WIFI_RETRY_MAX_ATTEMPTS) {
        if (r) r->active = false;
        return 0;
    }
    int64_t delay = wifi_retry_delay_ms(r->attempts);
    r->attempts++;
    r->due_ms = now_ms + delay;
    r->active = true;
    return delay;
}
static inline bool wifi_retry_due(const wifi_retry_t *r, int64_t now_ms)
{
    return r && r->active && now_ms >= r->due_ms;
}
static inline void wifi_retry_reset(wifi_retry_t *r)
{
    if (r) { r->attempts = 0; r->due_ms = 0; r->active = false; }
}
#ifdef __cplusplus
}
#endif
