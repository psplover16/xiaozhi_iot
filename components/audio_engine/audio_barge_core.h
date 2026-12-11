/* Barge-in 時間預算純函式（無 ESP 相依，供 host 測試）。 */
#ifndef AUDIO_BARGE_CORE_H
#define AUDIO_BARGE_CORE_H
#include <stdbool.h>
#include <stdint.h>
#define AUDIO_BARGE_IN_BUDGET_US 50000LL /* 50 ms */
static inline bool audio_barge_in_within_budget(int64_t elapsed_us)
{
    return elapsed_us >= 0 && elapsed_us < AUDIO_BARGE_IN_BUDGET_US;
}
#endif
