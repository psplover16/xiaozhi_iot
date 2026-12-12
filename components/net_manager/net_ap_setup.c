/**
 * @file net_ap_setup.c
 * @brief T-05-01/T-05-02: Xiaozhi-Setup open AP (APSTA) request state and
 *        idle-timeout policy. Owns only the requested/active flag plus
 *        the ap_timeout_t session; the Wi-Fi mode transition is applied
 *        by net_mode_ctrl_poll() on the net task so enter/exit/activity
 *        are safe to call from button, voice and httpd contexts.
 *        is_active reflects the request immediately.
 *
 * Session state is spinlock-guarded (CODE_REVIEW 2026-12-12): it is
 * touched from button/httpd/net/event contexts and must not tear.
 * External calls (config copy, switch, mode apply) happen unlocked.
 *
 * Timeout policy (ap_setup_core.h): first-setup (no SSID yet / after
 * factory reset) never times out; manual AP closes after 5 min without
 * actual user operation (dashboard polling does not reset); successful
 * config save closes it immediately (short grace for the HTTP reply).
 * STA-unreachable fallback AP also has no idle timeout (it is the only
 * reconfigure path), but auto-closes when STA recovers unless the user
 * has engaged with it, in which case it becomes a manual session.
 */
#include "net_manager_priv.h"

#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "net_ap_setup";
#define AP_SAVE_EXIT_GRACE_MS 500LL

static atomic_bool s_ap_active = false;  /* requested (optimistic) */
static atomic_bool s_ap_running = false; /* AP interface actually up */
/* Everything below is guarded by s_lock. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool         s_auto_suppressed = false; /* exited first-setup w/o SSID */
static bool         s_fallback = false;        /* STA-unreachable fallback */
static ap_timeout_t s_session = {0};

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static bool has_ssid(void)
{
    sys_config_t cfg;
    net_mgr_get_config_copy(&cfg);
    return cfg.wifi_ssid[0] != '\0';
}

static esp_err_t enter_common(bool first_setup, bool fallback)
{
    bool first = first_setup || fallback || !has_ssid();
    bool was_active = atomic_exchange(&s_ap_active, true);
    taskENTER_CRITICAL(&s_lock);
    s_auto_suppressed = false;
    s_fallback = fallback && !was_active ? true : s_fallback && fallback;
    ap_timeout_start(&s_session, first, now_ms());
    bool first_session = s_session.first_setup;
    taskEXIT_CRITICAL(&s_lock);
    if (!net_switch_wifi()) {
        /* Entering setup implies Wi-Fi on (legacy force-AP behaviour).
         * AP flag is already set, so the switch handler keeps it. */
        (void)net_manager_set_wifi_enabled(true);
    }
    net_mode_ctrl_mark_dirty();
    net_mode_ctrl_refresh_state();
    if (!was_active) {
        ESP_LOGI(TAG, "Enter AP setup (%s): open %s APSTA, STA kept if connected",
                 fallback ? "STA fallback, no timeout"
                 : first_session ? "first-setup, no timeout"
                                 : "manual, 5min idle timeout",
                 NET_AP_SETUP_SSID);
    }
    return ESP_OK;
}

/* first_setup=true for first boot / factory-reset entry. With no SSID
 * configured every entry is first-setup regardless of the caller. */
esp_err_t net_ap_enter(bool first_setup)
{
    return enter_common(first_setup, false);
}

esp_err_t net_mode_enter_ap_setup(void)
{
    return net_ap_enter(false); /* daily/manual entry */
}

/* STA unreachable after retries: stay up for reconfiguration instead
 * of being closed by the daily 5-minute idle timeout. */
esp_err_t net_ap_enter_fallback(void)
{
    return enter_common(false, true);
}

esp_err_t net_mode_exit_ap_setup(void)
{
    bool ssid = has_ssid();
    bool was_active = atomic_exchange(&s_ap_active, false);
    if (!was_active) {
        return ESP_OK; /* idempotent; do not suppress future auto setup */
    }
    taskENTER_CRITICAL(&s_lock);
    /* Suppress auto re-entry only when leaving first-setup with still
     * no SSID; otherwise the apply path would reopen the AP at once.
     * Daily timeout / save-success exits never suppress. */
    s_auto_suppressed = s_session.first_setup && !ssid;
    s_fallback = false;
    ap_timeout_stop(&s_session);
    taskEXIT_CRITICAL(&s_lock);
    net_mode_ctrl_mark_dirty();
    net_mode_ctrl_refresh_state();
    ESP_LOGI(TAG, "Exit AP setup: AP off, STA kept if connected");
    return ESP_OK;
}

bool net_mode_is_ap_setup_active(void)
{
    return atomic_load(&s_ap_active);
}

bool net_ap_is_first_setup(void)
{
    taskENTER_CRITICAL(&s_lock);
    bool v = s_session.active && s_session.first_setup;
    taskEXIT_CRITICAL(&s_lock);
    return v;
}

/* Actual user operation on the web UI (page load / save / switch /
 * control). Dashboard /status polling must NOT call this. Engaging
 * with a fallback AP converts it to a manual session. */
void net_ap_note_user_activity(void)
{
    taskENTER_CRITICAL(&s_lock);
    if (s_fallback) {
        s_fallback = false;
        s_session.first_setup = false; /* now a manual 5-min session */
    }
    ap_timeout_note_activity(&s_session, AP_ACTIVITY_USER, now_ms());
    taskEXIT_CRITICAL(&s_lock);
}

/* STA recovered: an untouched fallback AP has served its purpose. */
void net_ap_on_sta_connected(void)
{
    taskENTER_CRITICAL(&s_lock);
    bool close_it = s_fallback;
    taskEXIT_CRITICAL(&s_lock);
    if (close_it) {
        ESP_LOGI(TAG, "STA recovered: closing fallback AP");
        (void)net_mode_exit_ap_setup();
    }
}

/* Successful save: close the AP right away, with a short grace so the
 * HTTP success response reaches the phone before the hotspot drops. */
void net_ap_exit_after_save(void)
{
    if (atomic_load(&s_ap_active)) {
        taskENTER_CRITICAL(&s_lock);
        ap_timeout_schedule_exit(&s_session, now_ms(), AP_SAVE_EXIT_GRACE_MS);
        taskEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "Config saved: closing AP setup");
    }
}

/* Net-task poll: enforce idle timeout / scheduled save exit. */
void net_ap_poll(void)
{
    if (!atomic_load(&s_ap_active)) return;
    taskENTER_CRITICAL(&s_lock);
    bool expired = ap_timeout_expired(&s_session, now_ms());
    bool save_exit = s_session.exit_pending;
    taskEXIT_CRITICAL(&s_lock);
    if (expired) {
        ESP_LOGI(TAG, "AP setup %s: closing (STA kept if connected)",
                 save_exit ? "save-exit" : "5min idle timeout");
        (void)net_mode_exit_ap_setup();
    }
}

bool net_ap_is_running(void)
{
    return atomic_load(&s_ap_running);
}

void net_ap_set_running(bool running)
{
    atomic_store(&s_ap_running, running);
}

/* Called from the apply path: resolves auto first-setup entry when no
 * STA SSID is configured yet (first boot / after factory reset). */
bool net_ap_wanted(bool ssid_configured)
{
    if (atomic_load(&s_ap_active)) {
        return true;
    }
    taskENTER_CRITICAL(&s_lock);
    bool suppressed = s_auto_suppressed;
    taskEXIT_CRITICAL(&s_lock);
    if (!ssid_configured && !suppressed) {
        atomic_store(&s_ap_active, true);
        taskENTER_CRITICAL(&s_lock);
        ap_timeout_start(&s_session, true, now_ms());
        taskEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "No STA SSID: auto first-setup AP %s (no timeout)",
                 NET_AP_SETUP_SSID);
        return true;
    }
    return false;
}

/* Wi-Fi switch turned off: drop the AP request and clear suppression so
 * turning Wi-Fi back on with no SSID re-enters first-setup AP. */
void net_ap_clear(void)
{
    atomic_store(&s_ap_active, false);
    atomic_store(&s_ap_running, false);
    taskENTER_CRITICAL(&s_lock);
    s_auto_suppressed = false;
    s_fallback = false;
    ap_timeout_stop(&s_session);
    taskEXIT_CRITICAL(&s_lock);
}
