#include "unity.h"
#include "net_manager.h"
#include "cloud_proto_core.h"
#include "../net_manager_priv.h"
#include <string.h>

/* T-05-06 Phase 5 Unity彙整 (this file <=180 lines). Coverage map:
 *  APSTA enter/exit, first-setup no-timeout, daily 5-min timeout,
 *  dashboard poll no-reset, save-close ...... this file (T-05-01/02)
 *  button gestures (1.5-3s invalid zone; old 1.5s-AP expectation
 *  removed, AP opens only on 3-10s release) .. test_button.c (G-09)
 *  form fields, SGP41 forced 1s, URL ws/wss reject, warning-field
 *  validation, mask/empty keep, clear, no plaintext .. test_web_config.c
 *  dashboard JSON sources/nulls ............. test_dashboard.c
 *  batch JSON/ACK/partial/health/backoff .... test_cloud_proto.c
 *  partial-ACK drain + failure retention .... this file (G-06A)
 * Unity compiled into firmware; hardware run pending. */
static void reset_net_ctrl_state(void)
{
    net_manager_register_hooks(NULL);
    (void)net_mode_exit_ap_setup();
    net_mode_ctrl_init(false);
    (void)net_manager_set_wifi_enabled(true);
    net_manager_set_cloud_enabled(true);
}

TEST_CASE("T-OPT-03/04 dual-switch and legacy voice mode", "[net_manager]")
{
    reset_net_ctrl_state();
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_manager_set_mode(NET_MODE_OFFLINE));
    TEST_ASSERT_FALSE(net_manager_is_wifi_enabled());
    TEST_ASSERT_EQUAL_INT(NET_MODE_OFFLINE, net_manager_get_mode());
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_manager_set_mode(NET_MODE_WEB_CFG));
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    TEST_ASSERT_TRUE(net_mode_ctrl_is_ap_mode());
    TEST_ASSERT_EQUAL_INT(WIFI_CONN_STATE_AP_SETUP,
                          net_manager_get_wifi_state());
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_manager_set_mode(NET_MODE_ONLINE));
    TEST_ASSERT_TRUE(net_manager_is_cloud_enabled());
    TEST_ASSERT_FALSE(net_mode_ctrl_is_ap_mode());
    TEST_ASSERT_EQUAL_INT(WIFI_CONN_STATE_CONNECTING,
                          net_manager_get_wifi_state());
    char ip_disp[32] = {0};
    net_manager_format_ip_display("192.168.1.88", true, ip_disp,
                                  sizeof(ip_disp));
    TEST_ASSERT_EQUAL_STRING("192.168.1.88", ip_disp);
    net_manager_set_cloud_enabled(false);
    TEST_ASSERT_FALSE(net_mode_ctrl_is_cloud_active());
    net_manager_format_ip_display("192.168.1.88", false, ip_disp,
                                  sizeof(ip_disp));
    TEST_ASSERT_EQUAL_STRING("192.168.1.88 [LAN]", ip_disp);
}

static sensor_record_t s_hist[3];
static size_t s_idx, s_up_cnt;
static int s_up_mode; /* 0=full ACK, 1=partial(1), 2=fail, 3=zero-progress */
static esp_err_t mock_peek(sensor_record_t *o, size_t m, size_t *n, void *c)
{
    (void)c;
    size_t rem = s_idx < 3U ? 3U - s_idx : 0U;
    size_t k = rem < m ? rem : m;
    for (size_t i = 0; i < k; i++) o[i] = s_hist[s_idx + i];
    *n = k;
    return ESP_OK;
}
static esp_err_t mock_ack(size_t n, void *c)
{
    (void)c; s_idx += n; return ESP_OK;
}
static esp_err_t mock_upload(const sensor_record_t *b, size_t n, size_t *acc)
{
    (void)b;
    if (s_up_mode == 2) { *acc = 0; return ESP_FAIL; }
    *acc = s_up_mode == 1 ? 1U : (s_up_mode == 3 ? 0U : n);
    s_up_cnt += *acc;
    return ESP_OK;
}
static void setup_drain(int mode)
{
    memset(s_hist, 0, sizeof(s_hist));
    for (int i = 0; i < 3; i++) {
        s_hist[i].timestamp = 1700000100U + (uint32_t)i * 100U;
        s_hist[i].seq_id = (uint16_t)(10 + i);
    }
    s_idx = 0; s_up_cnt = 0; s_up_mode = mode;
    sync_engine_clear_sources();
    const sync_source_t src = {"mock", mock_peek, mock_ack, NULL};
    TEST_ASSERT_EQUAL_INT(ESP_OK, sync_engine_register_source(&src));
    sync_engine_lock_live();
}

TEST_CASE("sync_engine FIFO drain and live lock", "[net_manager]")
{
    setup_drain(0);
    TEST_ASSERT_FALSE(sync_engine_is_live_unlocked());
    TEST_ASSERT_EQUAL_INT(ESP_OK, sync_engine_execute(mock_upload));
    TEST_ASSERT_TRUE(sync_engine_is_live_unlocked());
    TEST_ASSERT_EQUAL_UINT(3U, (unsigned)s_up_cnt);
    TEST_ASSERT_EQUAL_UINT(3U, (unsigned)s_idx);
    sync_engine_clear_sources();
}

TEST_CASE("T-05-06 partial ACK advances prefix only; failure retains",
          "[net_manager]")
{
    setup_drain(1); /* server accepts 1 per request: 1+1+1 drains */
    TEST_ASSERT_EQUAL_INT(ESP_OK, sync_engine_execute(mock_upload));
    TEST_ASSERT_EQUAL_UINT(3U, (unsigned)s_idx);
    setup_drain(2); /* ACK lost / token error: nothing advances */
    TEST_ASSERT_NOT_EQUAL(ESP_OK, sync_engine_execute(mock_upload));
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)s_idx);
    TEST_ASSERT_FALSE(sync_engine_is_live_unlocked());
    setup_drain(3); /* zero progress must stop, not spin or delete */
    TEST_ASSERT_NOT_EQUAL(ESP_OK, sync_engine_execute(mock_upload));
    TEST_ASSERT_EQUAL_UINT(0U, (unsigned)s_idx);
    sync_engine_clear_sources();
}

TEST_CASE("T-05-01 AP setup enter/exit/active (APSTA)", "[net_manager]")
{
    reset_net_ctrl_state();
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    TEST_ASSERT_EQUAL_STRING("Xiaozhi-Setup", NET_AP_SETUP_SSID);
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_mode_enter_ap_setup());
    TEST_ASSERT_TRUE(net_mode_is_ap_setup_active());
    TEST_ASSERT_TRUE(net_mode_ctrl_is_ap_mode());
    TEST_ASSERT_EQUAL_INT(NET_MODE_WEB_CFG, net_manager_get_mode());
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_mode_enter_ap_setup()); /* idempotent */
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_mode_exit_ap_setup());
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled()); /* STA switch stays */
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_mode_exit_ap_setup());
    (void)net_manager_set_wifi_enabled(false);
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_mode_enter_ap_setup());
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    (void)net_manager_set_wifi_enabled(false);
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    TEST_ASSERT_EQUAL_INT(WIFI_CONN_STATE_OFF, net_manager_get_wifi_state());
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_mode_enter_ap_setup());
    TEST_ASSERT_EQUAL_INT(ESP_OK, net_manager_set_mode(NET_MODE_ONLINE));
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
}

TEST_CASE("T-05-02/06 AP timeout: first exempt, poll no reset, save closes",
          "[net_manager]")
{
    ap_timeout_t t = {0};
    ap_timeout_start(&t, false, 1000); /* daily: exactly 5 min idle */
    TEST_ASSERT_FALSE(ap_timeout_expired(&t, 1000 + 299999));
    TEST_ASSERT_TRUE(ap_timeout_expired(&t, 1000 + NET_AP_SETUP_TIMEOUT_MS));
    ap_timeout_start(&t, false, 0); /* dashboard poll never resets */
    ap_timeout_note_activity(&t, AP_ACTIVITY_DASHBOARD_POLL, 290000);
    TEST_ASSERT_TRUE(ap_timeout_expired(&t, 300000));
    ap_timeout_start(&t, false, 0); /* real user activity does */
    ap_timeout_note_activity(&t, AP_ACTIVITY_USER, 240000);
    TEST_ASSERT_FALSE(ap_timeout_expired(&t, 300000));
    ap_timeout_stop(&t);
    ap_timeout_start(&t, true, 0); /* first-setup: never times out */
    TEST_ASSERT_FALSE(ap_timeout_expired(&t, 86400000LL));
    ap_timeout_start(&t, false, 2000); /* re-entry cannot downgrade */
    TEST_ASSERT_TRUE(t.first_setup);
    ap_timeout_schedule_exit(&t, 5000, 500); /* save success closes */
    TEST_ASSERT_FALSE(ap_timeout_expired(&t, 5499));
    TEST_ASSERT_TRUE(ap_timeout_expired(&t, 5500));
}

TEST_CASE("T-05-06 test-connection verdicts touch no data", "[net_manager]")
{
    /* Probe eligibility + health verdicts (transport in cloud_client.c
     * has no storage access, so testing cannot mark/delete records). */
    TEST_ASSERT_EQUAL_INT(CLOUD_INELIGIBLE_NO_URL,
                          cloud_check_eligible(true, "", "tok"));
    TEST_ASSERT_EQUAL_INT(CLOUD_INELIGIBLE_NO_TOKEN,
                          cloud_check_eligible(true, "http://h", ""));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_OK,
                          cloud_health_evaluate(200, "{\"schema_version\":1}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_AUTH, cloud_health_evaluate(403, "{}"));
    TEST_ASSERT_EQUAL_INT(CLOUD_HEALTH_NOT_DEPLOYED, cloud_health_evaluate(404, "{}"));
}

/* T-06-01: busy/stage visible during drain; a record spilled offline
 * mid-drain (ack hook grows the source) is drained by the
 * verification pass before live unlocks, never stranded. */
static size_t s_grow_total;
static bool   s_saw_busy;
static esp_err_t grow_peek(sensor_record_t *o, size_t m, size_t *n, void *c)
{
    (void)c;
    size_t rem = s_idx < s_grow_total ? s_grow_total - s_idx : 0U;
    size_t k = rem < m ? rem : m;
    for (size_t i = 0; i < k; i++) {
        o[i] = s_hist[0];
        o[i].seq_id = (uint16_t)(10U + s_idx + i);
        o[i].timestamp = 1700000100U + (uint32_t)(s_idx + i) * 100U;
    }
    *n = k;
    return ESP_OK;
}
static esp_err_t grow_ack(size_t n, void *c)
{
    (void)c;
    s_idx += n;
    if (s_grow_total == 3U) s_grow_total = 4U; /* late offline spill */
    return ESP_OK;
}
static esp_err_t grow_upload(const sensor_record_t *b, size_t n, size_t *acc)
{
    (void)b;
    s_saw_busy = sync_pipeline_is_busy() &&
                 sync_pipeline_stage() == SYNC_STAGE_SD;
    *acc = n;
    return ESP_OK;
}
TEST_CASE("T-06-01 pipeline busy/stage and late-spill verification",
          "[net_manager]")
{
    setup_drain(0);
    sync_engine_clear_sources();
    s_grow_total = 3U; s_idx = 0; s_saw_busy = false;
    const sync_source_t src = {"sd", grow_peek, grow_ack, NULL};
    TEST_ASSERT_EQUAL_INT(ESP_OK, sync_engine_register_source(&src));
    sync_pipeline_trigger();
    TEST_ASSERT_TRUE(sync_pipeline_is_busy()); /* pending trigger */
    TEST_ASSERT_FALSE(sync_engine_is_live_unlocked());
    TEST_ASSERT_EQUAL_INT(ESP_OK, sync_engine_execute(grow_upload));
    TEST_ASSERT_TRUE(s_saw_busy);
    TEST_ASSERT_EQUAL_UINT(4U, (unsigned)s_idx); /* late record drained */
    TEST_ASSERT_TRUE(sync_engine_is_live_unlocked());
    TEST_ASSERT_EQUAL_INT(SYNC_STAGE_LIVE, sync_pipeline_stage());
    sync_engine_clear_sources();
}
