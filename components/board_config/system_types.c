/**
 * @file system_types.c
 * @brief Shared system type helpers (thread-safe sensor cache snapshot, config defaults).
 */

#include "system_types.h"

void sensor_cache_copy_snapshot(const sensor_live_cache_t *src, sensor_live_cache_t *dst)
{
    if (src == NULL || dst == NULL) {
        return;
    }

    if (src->cache_mutex != NULL) {
        if (xSemaphoreTake(src->cache_mutex, pdMS_TO_TICKS(SENSOR_CACHE_MUTEX_TIMEOUT_MS)) != pdTRUE) {
            // Retain previous dst snapshot on mutex timeout so UI refresh does not drop frames.
            return;
        }
        *dst = *src;
        dst->cache_mutex = NULL;
        xSemaphoreGive(src->cache_mutex);
        return;
    }

    *dst = *src;
    dst->cache_mutex = NULL;
}
