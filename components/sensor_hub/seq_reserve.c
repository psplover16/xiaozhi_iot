#include "seq_reserve.h"
#include <string.h>
#include "board_config.h"
#include "esp_log.h"
#include "nvs.h"

static const char *TAG = "seq_reserve";
#define SEQ_HW_NAMESPACE "seq_hw"
#define SEQ_HW_MAGIC     0x585A4857UL /* "XZHW" */

static bool     s_loaded;       /* persisted bound read (lazy boot) */
static bool     s_have_bound;   /* reserved-until bound is valid */
static uint32_t s_bound_epoch;  /* exclusive: seq < bound is issued */
static uint16_t s_bound_seq;

static uint32_t bound_crc(uint32_t epoch, uint16_t seq)
{
    uint32_t fields[3] = {SEQ_HW_MAGIC, epoch, seq};
    return board_calc_crc32((const uint8_t *)fields, sizeof(fields));
}

static void load_bound(void)
{
    s_loaded = true;
    nvs_handle_t nvs;
    if (nvs_open(SEQ_HW_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        ESP_LOGI(TAG, "no seq high-water yet (first boot/legacy): "
                 "scan+watermark only, reserving from current next");
        return;
    }
    uint32_t epoch = 0, crc = 0;
    uint16_t seq = 0;
    bool ok = nvs_get_u32(nvs, "epoch", &epoch) == ESP_OK &&
              nvs_get_u16(nvs, "next", &seq) == ESP_OK &&
              nvs_get_u32(nvs, "crc", &crc) == ESP_OK &&
              crc == bound_crc(epoch, seq);
    nvs_close(nvs);
    if (!ok) {
        ESP_LOGW(TAG, "seq high-water corrupt: ignoring bound, "
                 "scan+watermark only this boot");
        return;
    }
    s_have_bound = true;
    s_bound_epoch = epoch;
    s_bound_seq = seq;
}

static bool persist_bound(uint32_t epoch, uint16_t seq)
{
    nvs_handle_t nvs;
    if (nvs_open(SEQ_HW_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK)
        return false;
    esp_err_t err = nvs_set_u32(nvs, "epoch", epoch);
    if (err == ESP_OK) err = nvs_set_u16(nvs, "next", seq);
    if (err == ESP_OK) err = nvs_set_u32(nvs, "crc", bound_crc(epoch, seq));
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err == ESP_OK;
}

bool seq_reserve_ensure(seq_state_t *st)
{
    if (st == NULL) return false;
    if (!st->initialized) {
        st->seq_epoch = 0U;
        st->next_seq = 0U;
        st->initialized = true;
    }
    if (!s_loaded) load_bound();
    if (s_have_bound &&
        seq_compare(s_bound_epoch, s_bound_seq,
                    st->seq_epoch, st->next_seq) > 0) {
        /* Skip the unused tail of the previous boot's block: those
         * seq values may have been issued, never reuse them. */
        ESP_LOGI(TAG, "seq skip to reserved bound epoch=%lu next=%u",
                 (unsigned long)s_bound_epoch, (unsigned)s_bound_seq);
        st->seq_epoch = s_bound_epoch;
        st->next_seq = s_bound_seq;
    }
    if (s_have_bound &&
        seq_compare(st->seq_epoch, st->next_seq,
                    s_bound_epoch, s_bound_seq) < 0) {
        return true; /* inside the persisted block */
    }
    uint32_t total = (uint32_t)st->next_seq + SEQ_RESERVE_BLOCK;
    uint32_t end_epoch = st->seq_epoch + total / 65536U;
    uint16_t end_seq = (uint16_t)(total % 65536U);
    if (!persist_bound(end_epoch, end_seq)) {
        ESP_LOGE(TAG, "seq block reserve persist failed: refusing to "
                 "issue unreserved seq (retry next cycle)");
        return false;
    }
    s_have_bound = true;
    s_bound_epoch = end_epoch;
    s_bound_seq = end_seq;
    ESP_LOGI(TAG, "seq block reserved until epoch=%lu next=%u",
             (unsigned long)end_epoch, (unsigned)end_seq);
    return true;
}
