#pragma once
#include <stdbool.h>
#include "system_types.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Seq high-water block reservation (audit fix): issued seq values
 * must never be reused after reboot, even when every record was
 * already synced/flushed and recycled (scan + watermark then see
 * nothing). Blocks of SEQ_RESERVE_BLOCK are reserved in NVS
 * ("seq_hw", separate from the synced/flushed watermark, which this
 * never touches) before any seq in the block is issued; on boot the
 * allocator skips to the persisted reserved-until bound, accepting
 * a gap of up to one block. Caller holds the hub cache mutex. */
#define SEQ_RESERVE_BLOCK 128U

/* Ensure st->next is inside a persisted reserved block, raising it
 * past the persisted bound first (lazy boot load). False = NVS
 * persist failed: caller must not issue a seq this cycle. */
bool seq_reserve_ensure(seq_state_t *st);
#ifdef __cplusplus
}
#endif
