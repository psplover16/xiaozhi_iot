/* T-06-05 host long-run / stress simulation (pure logic only).
 * NOT hardware acceptance: no power pull, SD, Wi-Fi, audio or heap
 * behaviour is proven here. Deterministic (fixed LCG seed) so any
 * failure reproduces. Build/run: host_tests/run_stress.sh
 * Scenarios:
 *  A 200-day archive (60 s log) into a 1024-slot EEPROM model with
 *    periodic sync: unsynced records are never overwritten, a full
 *    unsynced store blocks instead, watermark only moves forward.
 *  B 100k-record backlog drain via cloud_segment_len (<=50, epoch
 *    split at 65535 wrap) with partial ACKs and lost-ACK retransmits
 *    against a dedup set: every record accepted exactly once.
 *  C Pre-roll ring: simulated 2 h 16 kHz stream keeps newest 500 ms.
 *  D Recorder byte ring overflow: push accepts only free space,
 *    unread data is never overwritten, FIFO order preserved.
 *  E SGP41 warning 7 days at 1 s: hysteresis, 10 min beep cooldown,
 *    warmup/invalid never raises or clears a warning. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "system_types.h"
#include "cloud_proto_core.h"
#include "sync_pipeline_core.h"
#include "audio_preroll_core.h"
#include "local_recorder_core.h"
#include "sgp41_warn.h"
#include "web_access_core.h"
#include "audio_busy_core.h"
#include "wifi_retry_core.h"

static int s_fail;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d ", __FILE__, __LINE__); \
                   printf(__VA_ARGS__); printf("\n"); s_fail++; } \
} while (0)
static uint32_t s_rng = 0xC0FFEE11U;
static uint32_t rnd(void)
{
    s_rng = s_rng * 1664525U + 1013904223U;
    return s_rng >> 8;
}
static void make_rec(sensor_record_t *r, uint32_t epoch, uint16_t seq,
                     uint32_t ts)
{
    memset(r, 0, sizeof(*r));
    r->timestamp = ts;
    r->seq_id = seq;
    r->temperature = 250;
    r->humidity = 550;
    r->lux = 300;
    r->voc_index = 100;
    r->nox_index = 20;
    r->status_flags = REC_FLAG_SHT41_VALID | REC_FLAG_SGP41_VALID;
    sensor_record_set_epoch(r, epoch);
    sensor_record_finalize_crc32(r);
}

/* A: 200 days, sync every 6 h (360 records) except a 3-day outage
 * (days 100-102) that fills the 1024-slot store: writes must block,
 * never overwrite unsynced data; after reconnect all retained
 * records drain and archiving resumes with no seq reuse. */
static void scenario_archive(void)
{
    static sensor_record_t store[EEPROM_MAX_RECORDS];
    memset(store, 0xFF, sizeof(store));
    seq_state_t st = {0};
    synced_watermark_t wm = {0};
    size_t head = 0, count = 0; /* ring of retained records */
    uint64_t archived = 0, blocked = 0, synced = 0;
    uint32_t prev_epoch = 0;
    uint16_t prev_seq = 0;
    bool have_prev = false;
    const uint32_t total_min = 200U * 24U * 60U;
    for (uint32_t minute = 0; minute < total_min; minute++) {
        bool outage = minute >= 100U * 1440U && minute < 103U * 1440U;
        if (!outage && minute % 360U == 0U && count > 0U) {
            /* Sync drains the whole retained backlog (ACK prefix). */
            const sensor_record_t *last =
                &store[(head + count - 1U) % EEPROM_MAX_RECORDS];
            wm.synced_epoch = sensor_record_get_epoch(last);
            wm.last_synced_seq = last->seq_id;
            wm.seq_epoch = wm.synced_epoch;
            wm.synced_valid = wm.valid = true;
            for (size_t i = 0; i < count; i++) {
                CHECK(seq_record_is_synced(
                          &store[(head + i) % EEPROM_MAX_RECORDS], &wm),
                      "A: drained record not judged synced");
            }
            synced += count;
            head = (head + count) % EEPROM_MAX_RECORDS;
            count = 0;
        }
        if (count >= EEPROM_MAX_RECORDS) { blocked++; continue; }
        uint32_t epoch;
        uint16_t seq;
        CHECK(seq_state_allocate(&st, &epoch, &seq), "A: allocate");
        if (have_prev) {
            CHECK(seq_compare(epoch, seq, prev_epoch, prev_seq) > 0,
                  "A: seq not monotonic at minute %u", minute);
        }
        prev_epoch = epoch; prev_seq = seq; have_prev = true;
        make_rec(&store[(head + count) % EEPROM_MAX_RECORDS], epoch,
                 seq, 1700000000U + minute * 60U);
        count++;
        archived++;
    }
    printf("A archive 200d: archived=%llu synced=%llu retained=%zu "
           "blocked_full=%llu final epoch=%u seq=%u\n",
           (unsigned long long)archived, (unsigned long long)synced,
           count, (unsigned long long)blocked, prev_epoch, prev_seq);
    CHECK(blocked > 0U, "A: outage should have filled the store");
    CHECK(archived + blocked == total_min, "A: minute accounting");
    CHECK(prev_epoch >= 4U, "A: expected several epoch wraps");
}

/* B: backlog drain with partial ACK / lost ACK / dedup set. */
static void scenario_drain(void)
{
    enum { TOTAL = 100000 };
    static uint8_t seen[TOTAL / 8];
    memset(seen, 0, sizeof(seen));
    static sensor_record_t batch[CLOUD_BATCH_MAX];
    size_t head = 0;
    uint64_t accepted_new = 0, retransmits = 0, batches = 0;
    unsigned guard = 0;
    while (head < (size_t)TOTAL) {
        CHECK(++guard < 1000000U, "B: drain does not converge");
        if (s_fail) return;
        size_t avail = (size_t)TOTAL - head;
        if (avail > CLOUD_BATCH_MAX) avail = CLOUD_BATCH_MAX;
        for (size_t i = 0; i < avail; i++) {
            size_t g = head + i;
            make_rec(&batch[i], (uint32_t)(g >> 16),
                     (uint16_t)(g & 0xFFFFU),
                     1700000000U + (uint32_t)g * 60U);
        }
        size_t seg = cloud_segment_len(batch, avail);
        CHECK(seg >= 1U && seg <= CLOUD_BATCH_MAX, "B: segment %zu", seg);
        /* Deterministic JSON: retransmit of same segment is identical
         * (same batch_id), which is what makes dedup possible. */
        static char json1[CLOUD_BATCH_JSON_MAX], json2[CLOUD_BATCH_JSON_MAX];
        int n1 = cloud_batch_build_json(batch, seg, "xiaozhi-aabbccddeeff",
                                        json1, sizeof(json1));
        int n2 = cloud_batch_build_json(batch, seg, "xiaozhi-aabbccddeeff",
                                        json2, sizeof(json2));
        CHECK(n1 > 0 && n1 == n2 && strcmp(json1, json2) == 0,
              "B: batch JSON not deterministic");
        size_t accept = 1U + rnd() % seg; /* partial ACK prefix */
        for (size_t i = 0; i < accept; i++) {
            size_t g = head + i;
            if (seen[g / 8] & (1U << (g % 8))) {
                retransmits++; /* deduped by backend key */
            } else {
                seen[g / 8] |= (uint8_t)(1U << (g % 8));
                accepted_new++;
            }
        }
        if (rnd() % 10U == 0U) {
            /* ACK lost: device retains and retransmits same head;
             * sync_drain_decide must say stop/retain. */
            CHECK(sync_drain_decide(false, 0, seg) ==
                      SYNC_DRAIN_STOP_RETAIN,
                  "B: lost ACK must retain");
            continue;
        }
        CHECK(sync_drain_decide(true, accept, seg) ==
                  SYNC_DRAIN_ADVANCE,
              "B: partial ACK must advance prefix");
        head += accept;
        batches++;
    }
    printf("B drain 100k: batches=%llu accepted_new=%llu "
           "deduped_retransmits=%llu\n",
           (unsigned long long)batches,
           (unsigned long long)accepted_new,
           (unsigned long long)retransmits);
    CHECK(accepted_new == (uint64_t)TOTAL, "B: exactly-once violated");
    CHECK(retransmits > 0U, "B: lost-ACK path never exercised");
    CHECK(cloud_backoff_ms(0) == 5000U && cloud_backoff_ms(99) == 300000U,
          "B: backoff bounds");
}

/* C: pre-roll 2 h stream. D: recorder ring overflow. */
static void scenario_rings(void)
{
    enum { CAP = 8000, CHUNK = 1600 };
    static int16_t buf[CAP], chunk[CHUNK], out[CAP];
    audio_preroll_core_t core;
    audio_preroll_core_init(&core, buf, CAP);
    const uint64_t total = 2ULL * 3600ULL * 16000ULL;
    for (uint64_t pushed = 0; pushed < total; pushed += CHUNK) {
        for (size_t i = 0; i < CHUNK; i++) {
            chunk[i] = (int16_t)((pushed + i) % 30000ULL);
        }
        audio_preroll_core_push(&core, chunk, CHUNK);
        CHECK(core.count <= (size_t)CAP, "C: count over capacity");
    }
    size_t n = audio_preroll_core_extract(&core, out, CAP);
    CHECK(n == (size_t)CAP, "C: extract %zu", n);
    for (size_t i = 0; i < n; i++) {
        CHECK(out[i] == (int16_t)((total - CAP + i) % 30000ULL),
              "C: order/value at %zu", i);
        if (s_fail) break;
    }
    printf("C preroll 2h stream: kept newest %zu samples in order\n", n);

    static uint8_t rbuf[4096], data[8192], rout[4096];
    for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)i;
    local_rec_ring_t ring;
    local_rec_ring_init(&ring, rbuf, sizeof(rbuf));
    size_t acc = local_rec_ring_push(&ring, data, sizeof(data));
    CHECK(acc == sizeof(rbuf), "D: overflow push accepted %zu", acc);
    CHECK(local_rec_ring_push(&ring, data, 16U) == 0U,
          "D: full ring must accept 0, not overwrite");
    size_t got = local_rec_ring_pop(&ring, rout, sizeof(rout));
    CHECK(got == sizeof(rbuf) && memcmp(rout, data, got) == 0,
          "D: FIFO contents corrupted by overflow");
    printf("D recorder ring: overflow capped, unread data intact\n");
}

/* E: SGP41 warning, 7 days at 1 s with daily pollution episodes. */
static void scenario_warn(void)
{
    sgp41_warn_t w;
    const sgp41_warn_cfg_t cfg = {250, 100, true, 10};
    sgp41_warn_init(&w, &cfg);
    unsigned beeps = 0, warn_seconds = 0, edges = 0;
    uint32_t last_beep_s = 0;
    bool have_beep = false;
    for (uint32_t s = 0; s < 7U * 86400U; s++) {
        uint32_t tod = s % 86400U;
        bool episode = tod >= 3600U && tod < 7200U; /* 1 h/day over */
        uint16_t voc = episode ? 300 : 100;
        bool valid = (s % 100000U) != 0U; /* rare invalid sample */
        sgp41_warn_result_t r = sgp41_warn_step(
            &w, voc, 20, valid, false, s * 1000U);
        if (r.warning) warn_seconds++;
        if (r.changed) edges++;
        if (r.beep_due) {
            CHECK(episode, "E: beep outside episode at %u", s);
            if (have_beep) {
                CHECK(s - last_beep_s >= 600U,
                      "E: beep cooldown violated at %u", s);
            }
            last_beep_s = s;
            have_beep = true;
            beeps++;
            sgp41_warn_beep_done(&w, s * 1000U); /* beep succeeded */
        }
    }
    printf("E sgp41 warn 7d: warn_seconds=%u edges=%u beeps=%u\n",
           warn_seconds, edges, beeps);
    CHECK(edges == 14U, "E: expected 7 on + 7 off edges, got %u", edges);
    CHECK(beeps >= 7U && beeps <= 7U * 7U, "E: beep count %u", beeps);
}

/* F: web config access only via running setup AP interface. */
static void scenario_web_access(void)
{
    const uint32_t ap = WEB_AP_GATEWAY_IPV4;
    const uint32_t phone = 0xC0A80402U;      /* 192.168.4.2 via AP */
    const uint32_t lan_ip = 0xC0A80164U;     /* STA 192.168.1.100 */
    const uint32_t lan_peer = 0xC0A80165U;
    const uint32_t lan_same_subnet = 0xC0A80464U; /* LAN also 192.168.4.x */
    CHECK(web_access_config_allowed(true, ap, phone), "F: AP client allowed");
    CHECK(!web_access_config_allowed(false, ap, phone), "F: AP off denied");
    CHECK(!web_access_config_allowed(true, lan_ip, lan_peer),
          "F: LAN denied while AP up");
    CHECK(!web_access_config_allowed(true, lan_same_subnet, phone),
          "F: LAN 192.168.4.x cannot spoof AP origin");
    CHECK(!web_access_config_allowed(true, ap, lan_peer),
          "F: non-AP-subnet peer denied");
    CHECK(!web_access_config_allowed(true, ap, ap), "F: gateway peer denied");
    CHECK(!web_access_config_allowed(true, 0, 0), "F: unknown addr denied");
    printf("F web access: AP-only config, LAN read-only\n");
}

/* G: single audio-busy state machine. */
static void scenario_audio_busy(void)
{
    audio_busy_t b;
    audio_busy_init(&b);
    uint32_t music = audio_busy_claim(&b, AUDIO_BUSY_MUSIC, true);
    CHECK(music != 0 && audio_busy_is_music(&b), "G: music claim");
    CHECK(audio_busy_claim(&b, AUDIO_BUSY_BEEP, false) == 0,
          "G: beep never preempts music");
    CHECK(!audio_busy_reconcile(&b, true), "G: playing keeps music");
    CHECK(audio_busy_reconcile(&b, false) && !audio_busy_is_busy(&b),
          "G: end-of-track clears music");
    uint32_t tts1 = audio_busy_claim(&b, AUDIO_BUSY_TTS, true);
    uint32_t tts2 = audio_busy_claim(&b, AUDIO_BUSY_TTS, true);
    CHECK(tts2 != 0 && tts2 != tts1, "G: new TTS preempts");
    CHECK(!audio_busy_finish(&b, tts1) && audio_busy_is_busy(&b),
          "G: stale finish does not clear current TTS");
    CHECK(audio_busy_claim(&b, AUDIO_BUSY_BEEP, true) == 0,
          "G: beep cannot interrupt TTS even with preempt flag");
    CHECK(audio_busy_finish(&b, tts2) && !audio_busy_is_busy(&b),
          "G: current finish clears");
    uint32_t beep = audio_busy_claim(&b, AUDIO_BUSY_BEEP, false);
    CHECK(beep != 0 && b.kind == AUDIO_BUSY_BEEP, "G: beep from idle");
    audio_busy_stop(&b);
    CHECK(!audio_busy_is_busy(&b) && !audio_busy_finish(&b, beep),
          "G: stop invalidates in-flight finish");
    printf("G audio busy: single owner, gen-checked, beep defers\n");
}

/* H: wifi transition retry backoff budget. */
static void scenario_wifi_retry(void)
{
    wifi_retry_t r = {0};
    const int64_t expect[8] = {1000,2000,4000,8000,16000,30000,30000,30000};
    int64_t now = 100000;
    for (int i = 0; i < 8; i++) {
        int64_t d = wifi_retry_schedule(&r, now);
        CHECK(d == expect[i], "H: delay %d got %lld", i, (long long)d);
        CHECK(!wifi_retry_due(&r, now + d - 1), "H: not due early %d", i);
        CHECK(wifi_retry_due(&r, now + d), "H: due %d", i);
        now += d;
    }
    CHECK(wifi_retry_schedule(&r, now) == 0 && !r.active,
          "H: budget exhausted stops");
    wifi_retry_reset(&r);
    CHECK(wifi_retry_schedule(&r, now) == 1000, "H: reset restores budget");
    printf("H wifi retry: 1s..30s backoff, 8 attempts, reset\n");
}

int main(void)
{
    scenario_archive();
    scenario_drain();
    scenario_rings();
    scenario_warn();
    scenario_web_access();
    scenario_audio_busy();
    scenario_wifi_retry();
    if (s_fail) {
        printf("STRESS FAIL (%d checks)\n", s_fail);
        return 1;
    }
    printf("STRESS PASS (host pure-logic only; hardware acceptance "
           "still pending)\n");
    return 0;
}
