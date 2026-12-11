/**
 * @file eeprom_search.c
 * @brief G-03/T-02-03/T-02-04 開機搜尋與舊佈局判定。
 * 不採純二分搜尋（T-02-03 規格三情境在此狀態機下不成立）：
 * (1) Index0 無效 != 全空：舊佈局遷移抹除 header、端點損壞、或
 *     回收寫入半截都使 slot0 無效而他處有未同步資料；
 * (2) 有效前綴+空白後綴僅未寫滿一輪時成立，回收已處理 slot 後
 *     有效區為環形旋轉、且混有損壞/封鎖 slot，二分探測無法分辨
 *     損壞與空白、也無法得出未同步佇列與 watermark 分類；
 * (3) Index0/1023 皆有效時 seq 斷層位置同樣受損壞/回收影響。
 * 誤判端點會覆寫未同步資料，故改有界全掃描（1024 slot、512B
 * chunk、64 次 sequential read），一次得出 write head、未同步
 * 佇列、max (epoch,seq)、損壞/舊佈局判定；零固定頁磨損（唯讀）。
 * 耗時以匯流排資料量為主，待硬體驗證，不宣稱 <10ms。
 * 損壞修復：僅寫入端點（max seq 下一 slot）或全空時唯一損壞 slot
 * 可覆寫修復；其餘損壞 slot 保留封鎖、警告，不當 record 上傳。
 * 舊佈局：XZST state 或 legacy sys_config（magic+CRC）可辨識時，
 * header 區 slot0..31 封鎖、data@0x400 起有效紀錄保守視為未同步
 * 保留待轉存；不可辨識非空白同樣保留，永不靜默刪除。
 */
#include "eeprom_priv.h"
#include <string.h>
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "eeprom_search";
#define LEGACY_HEADER_SLOTS (EEPROM_LEGACY_DATA_START_ADDR / EEPROM_RECORD_SIZE)
#define STATE_MAGIC 0x585A5354UL /* "XZST" G-01 state */

uint16_t eeprom_warn_threshold(void)
{
    uint8_t pct = (s_eeprom_ctx.warn_pct >= 50U && s_eeprom_ctx.warn_pct <= 99U)
                      ? s_eeprom_ctx.warn_pct
                      : SYS_CONFIG_DEFAULT_EEPROM_WARN_PCT;
    return (uint16_t)(EEPROM_MAX_RECORDS * pct / 100U); /* 90% -> 921 */
}

bool eeprom_slot_writable(uint16_t idx)
{
    uint8_t st = s_eeprom_ctx.slot_state[idx];
    return st == SLOT_BLANK || st == SLOT_PROCESSED || st == SLOT_REPAIR;
}

static bool is_blank(const sensor_record_t *r)
{
    const uint8_t *b = (const uint8_t *)r;
    for (size_t i = 0; i < sizeof(*r); i++)
        if (b[i] != 0xFFU) return false;
    return true;
}

static bool legacy_header_recognized(const sensor_record_t *slot0)
{
    /* slot0 若為有效新 record 已在呼叫端排除，避免 timestamp 誤判。 */
    uint32_t magic;
    memcpy(&magic, slot0, sizeof(magic));
    if (magic == STATE_MAGIC) {
        uint16_t count; uint32_t crc;
        memcpy(&count, (const uint8_t *)slot0 + 4, sizeof(count));
        memcpy(&crc, (const uint8_t *)slot0 + 8, sizeof(crc));
        if (count <= EEPROM_LEGACY_MAX_RECORDS &&
            crc == board_calc_crc32((const uint8_t *)slot0, 8U))
            return true;
    }
    if (magic == SYS_CONFIG_MAGIC) {
        sys_config_legacy_v1_t old;
        if (eeprom_io_read_bytes(EEPROM_LEGACY_CONFIG_ADDR, (uint8_t *)&old,
                                 sizeof(old)) == ESP_OK &&
            old.magic == SYS_CONFIG_MAGIC &&
            old.record_count <= EEPROM_LEGACY_MAX_RECORDS &&
            old.crc32 == board_calc_crc32((const uint8_t *)&old,
                                          offsetof(sys_config_legacy_v1_t, crc32)))
            return true;
    }
    /* backup header @0x0100（primary 損壞時） */
    uint8_t buf[sizeof(sys_config_legacy_v1_t)];
    if (eeprom_io_read_bytes(EEPROM_LEGACY_BACKUP_ADDR, buf, sizeof(buf)) == ESP_OK) {
        uint32_t m2; memcpy(&m2, buf, sizeof(m2));
        if (m2 == STATE_MAGIC) {
            uint32_t crc; memcpy(&crc, buf + 8, sizeof(crc));
            if (crc == board_calc_crc32(buf, 8U)) return true;
        }
        if (m2 == SYS_CONFIG_MAGIC) {
            sys_config_legacy_v1_t old;
            memcpy(&old, buf, sizeof(old));
            if (old.record_count <= EEPROM_LEGACY_MAX_RECORDS &&
                old.crc32 == board_calc_crc32(buf, offsetof(sys_config_legacy_v1_t, crc32)))
                return true;
        }
    }
    return false;
}

void eeprom_queue_insert_locked(uint16_t idx)
{
    uint16_t pos = s_eeprom_ctx.queue_count;
    while (pos > 0U) {
        uint16_t prev = s_eeprom_ctx.queue[pos - 1U];
        if (seq_compare(s_eeprom_ctx.slot_epoch[prev], s_eeprom_ctx.slot_seq[prev],
                        s_eeprom_ctx.slot_epoch[idx], s_eeprom_ctx.slot_seq[idx]) <= 0)
            break;
        s_eeprom_ctx.queue[pos] = prev;
        pos--;
    }
    s_eeprom_ctx.queue[pos] = idx;
    s_eeprom_ctx.queue_count++;
}

void eeprom_reclassify_queue_locked(void)
{
    uint16_t done = 0;
    while (done < s_eeprom_ctx.queue_count) {
        uint16_t idx = s_eeprom_ctx.queue[done];
        sensor_record_t probe = {0};
        probe.seq_id = s_eeprom_ctx.slot_seq[idx];
        sensor_record_set_epoch(&probe, s_eeprom_ctx.slot_epoch[idx]);
        if (!seq_record_is_processed(&probe, &s_eeprom_ctx.wm)) break;
        s_eeprom_ctx.slot_state[idx] = SLOT_PROCESSED;
        done++;
    }
    if (done > 0U) {
        memmove(&s_eeprom_ctx.queue[0], &s_eeprom_ctx.queue[done],
                (size_t)(s_eeprom_ctx.queue_count - done) * sizeof(uint16_t));
        s_eeprom_ctx.queue_count = (uint16_t)(s_eeprom_ctx.queue_count - done);
    }
    if (s_eeprom_ctx.queue_count < eeprom_warn_threshold())
        s_eeprom_ctx.warn_active = false;
}

esp_err_t eeprom_scan_locked(void)
{
    eeprom_bb_ctx_t *c = &s_eeprom_ctx;
    memset(c->slot_state, 0, sizeof(c->slot_state));
    c->queue_count = 0; c->valid_count = 0; c->corrupt_count = 0;
    c->legacy_pending = false; c->unrecognized = false;
    c->has_max = false; c->max_epoch = 0; c->max_seq = 0; c->max_slot = 0;
    c->warn_active = false;

    sensor_record_t buf[16];
    sensor_record_t slot0 = {0};
    for (uint16_t base = 0; base < EEPROM_MAX_RECORDS; base = (uint16_t)(base + 16U)) {
        esp_err_t err = eeprom_io_read_bytes((uint16_t)(base * EEPROM_RECORD_SIZE),
                                             (uint8_t *)buf, sizeof(buf));
        if (err != ESP_OK) return err;
        for (uint16_t i = 0; i < 16U; i++) {
            uint16_t idx = (uint16_t)(base + i);
            if (idx == 0U) slot0 = buf[i];
            if (is_blank(&buf[i])) {
                c->slot_state[idx] = SLOT_BLANK;
            } else if (sensor_record_crc32_valid(&buf[i])) {
                c->valid_count++;
                c->slot_seq[idx] = buf[i].seq_id;
                c->slot_epoch[idx] = sensor_record_get_epoch(&buf[i]);
                if (seq_record_is_processed(&buf[i], &c->wm)) {
                    c->slot_state[idx] = SLOT_PROCESSED;
                } else {
                    c->slot_state[idx] = SLOT_UNPROCESSED;
                    eeprom_queue_insert_locked(idx);
                }
                if (!c->has_max || seq_compare(c->slot_epoch[idx], c->slot_seq[idx],
                                               c->max_epoch, c->max_seq) > 0) {
                    c->has_max = true; c->max_epoch = c->slot_epoch[idx];
                    c->max_seq = c->slot_seq[idx]; c->max_slot = idx;
                }
            } else {
                c->slot_state[idx] = SLOT_CORRUPT;
                c->corrupt_count++;
            }
        }
    }

    /* 舊佈局判定：slot0 非有效 record 且 header 可辨識。 */
    if (c->slot_state[0] != SLOT_UNPROCESSED && c->slot_state[0] != SLOT_PROCESSED &&
        legacy_header_recognized(&slot0)) {
        c->legacy_pending = true;
        for (uint16_t idx = 0; idx < LEGACY_HEADER_SLOTS; idx++) {
            if (c->slot_state[idx] == SLOT_CORRUPT) c->corrupt_count--;
            c->slot_state[idx] = SLOT_BLOCKED;
        }
        ESP_LOGW(TAG, "Legacy EEPROM layout recognized: header slots blocked, "
                      "%u unsynced records retained for transfer", c->queue_count);
    } else if (c->corrupt_count > 0U) {
        /* 損壞非端點或外來資料（含全晶片無有效紀錄）：保留+警告，
         * 不得因 valid==0 就當空白晶片靜默使用/清除。 */
        c->unrecognized = true;
    }

    /* T-02-04 修復定位：寫入端點（max 下一 slot，含回收已處理
     * slot 的半截寫入）損壞可覆寫；全空時 slot0 唯一損壞亦然。
     * 舊佈局 header 區為 BLOCKED 不在此列，資料區端點損壞可修復，
     * 否則 corrupt_count 永不歸零、遷移永遠無法完成（死結）。
     * 其餘損壞 slot 保留封鎖：可能是未同步資料，禁止覆寫。 */
    uint16_t head = c->has_max ? (uint16_t)((c->max_slot + 1U) % EEPROM_MAX_RECORDS) : 0U;
    if (c->slot_state[head] == SLOT_CORRUPT &&
        (c->has_max || c->corrupt_count == 1U)) {
        c->slot_state[head] = SLOT_REPAIR;
        c->corrupt_count--;
        if (c->corrupt_count == 0U) c->unrecognized = false;
        ESP_LOGW(TAG, "Torn-write slot %u marked for repair overwrite", head);
    }
    c->write_idx = head;
    for (uint16_t n = 0; n < EEPROM_MAX_RECORDS; n++) {
        uint16_t idx = (uint16_t)((head + n) % EEPROM_MAX_RECORDS);
        if (eeprom_slot_writable(idx)) { c->write_idx = idx; break; }
    }
    if (c->queue_count >= eeprom_warn_threshold()) c->warn_active = true;
    ESP_LOGI(TAG, "scan: valid=%u unsynced=%u corrupt=%u write_idx=%u legacy=%d",
             c->valid_count, c->queue_count, c->corrupt_count, c->write_idx,
             (int)c->legacy_pending);
    return ESP_OK;
}

bool eeprom_legacy_migratable_locked(void)
{
    return s_eeprom_ctx.legacy_pending && s_eeprom_ctx.queue_count == 0U &&
           s_eeprom_ctx.corrupt_count == 0U;
}

esp_err_t eeprom_legacy_complete_locked(void)
{
    /* 僅在無未同步/損壞資料時抹 header 區，完成遷移；data 區已處理
     * slot 保留為可回收，不逐頁全擦。 */
    uint8_t erase[EEPROM_PAGE_SIZE];
    memset(erase, 0xFF, sizeof(erase));
    for (uint32_t addr = 0; addr < EEPROM_LEGACY_DATA_START_ADDR; addr += EEPROM_PAGE_SIZE) {
        esp_err_t err = eeprom_io_write_paged((uint16_t)addr, erase, EEPROM_PAGE_SIZE);
        if (err != ESP_OK) return err;
    }
    for (uint16_t idx = 0; idx < LEGACY_HEADER_SLOTS; idx++)
        s_eeprom_ctx.slot_state[idx] = SLOT_BLANK;
    s_eeprom_ctx.legacy_pending = false;
    s_eeprom_ctx.write_idx = 0U;
    ESP_LOGI(TAG, "Legacy EEPROM layout migration complete");
    return ESP_OK;
}
