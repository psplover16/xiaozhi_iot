#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-06-01: three-stage FIFO drain decisions (pure, host-testable).
 * Stage order is fixed by registration order in main: SD oldest .bin
 * files first, then EEPROM unsynced records, then PSRAM live upload
 * is unlocked. Only the ACK-accepted prefix may advance; partial ACK
 * advances that prefix and re-peeks, ACK loss / zero progress / an
 * over-claimed ACK stops the drain with everything retained. */

typedef enum {
    SYNC_STAGE_IDLE = 0, /* not draining (live may still be locked) */
    SYNC_STAGE_SD,       /* stage 1: SD .bin oldest-first */
    SYNC_STAGE_EEPROM,   /* stage 2: EEPROM watermark records */
    SYNC_STAGE_LIVE,     /* stage 3: backlog zero, live unlocked */
} sync_stage_t;

static inline sync_stage_t sync_stage_for_source(size_t idx)
{
    return idx == 0U ? SYNC_STAGE_SD : SYNC_STAGE_EEPROM;
}

typedef enum {
    SYNC_DRAIN_ADVANCE = 0, /* ack_oldest_batch(accepted), re-peek */
    SYNC_DRAIN_STOP_RETAIN, /* retain all unACKed, stop, backoff */
} sync_drain_verdict_t;

static inline sync_drain_verdict_t sync_drain_decide(bool upload_ok,
                                                     size_t accepted,
                                                     size_t count)
{
    if (!upload_ok || accepted == 0U || accepted > count) {
        return SYNC_DRAIN_STOP_RETAIN;
    }
    return SYNC_DRAIN_ADVANCE;
}

/* Retry gate: an explicit trigger (got-IP, cloud re-enabled, a live
 * record spilled offline) retries at once; otherwise the G-06A
 * backoff must have elapsed. Times are monotonic ms. */
static inline bool sync_retry_due(bool triggered, int64_t now_ms,
                                  int64_t last_ms, uint32_t wait_ms)
{
    if (triggered) return true;
    return (now_ms - last_ms) >= (int64_t)wait_ms;
}
#ifdef __cplusplus
}
#endif
