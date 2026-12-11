/**
 * @file net_ap_setup.c
 * @brief T-05-01/T-05-02: Xiaozhi-Setup open AP (APSTA) request state and
 *        idle-timeout policy. Owns only the requested/active flag plus
 *        the ap_timeout_t session; the Wi-Fi mode transition is applied
 *        by net_mode_ctrl_poll() on the net task so enter/exit/activity
 *        are safe to call from button, voice and httpd contexts.
 *        is_active reflects the request immediately.
 *
 * Timeout policy (ap_setup_core.h): first-setup (no SSID yet / after
 * factory reset) never times out; manual AP closes after 5 min without
 * actual user operation (dashboard polling does not reset); successful
 * config save closes it immediately (short grace for the HTTP reply).
 */
#include "net_manager_priv.h"

#include <stdatomic.h>
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "net_ap_setup";
#define AP_SAVE_EXIT_GRACE_MS 500LL

static atomic_bool s_ap_active = false;  /* requested (optimistic) */
static atomic_bool s_ap_running = false; /* AP interface actually up */
static bool        s_auto_suppressed = false; /* exited first-setup w/o SSID */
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

/* first_setup=true for first boot / factory-reset entry. With no SSID
 * configured every entry is first-setup regardless of the caller. */
esp_err_t net_ap_enter(bool first_setup)
{
    bool first = first_setup || !has_ssid();
    bool was_active = atomic_exchange(&s_ap_active, true);
    s_auto_suppressed = false;
    ap_timeout_start(&s_session, first, now_ms());
    if (!net_switch_wifi()) {
        /* Entering setup implies Wi-Fi on (legacy force-AP behaviour).
         * AP flag is already set, so the switch handler keeps it. */
        (void)net_manager_set_wifi_enabled(true);
    }
    net_mode_ctrl_mark_dirty();
    net_mode_ctrl_refresh_state();
    if (!was_active) {
        ESP_LOGI(TAG, "Enter AP setup (%s): open %s APSTA, STA kept if connected",
                 s_session.first_setup ? "first-setup, no timeout"
                                       : "manual, 5min idle timeout",
                 NET_AP_SETUP_SSID);
    }
    return ESP_OK;
}

esp_err_t net_mode_enter_ap_setup(void)
{
    return net_ap_enter(false); /* daily/manual entry */
}

esp_err_t net_mode_exit_ap_setup(void)
{
    bool was_active = atomic_exchange(&s_ap_active, false);
    if (!was_active) {
        return ESP_OK; /* idempotent; do not suppress future auto setup */
    }
    /* Suppress auto re-entry only when leaving first-setup with still
     * no SSID; otherwise the apply path would reopen the AP at once.
     * Daily timeout / save-success exits never suppress. */
    s_auto_suppressed = s_session.first_setup && !has_ssid();
    ap_timeout_stop(&s_session);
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
    return s_session.active && s_session.first_setup;
}

/* Actual user operation on the web UI (page load / save / switch /
 * control). Dashboard /status polling must NOT call this. */
void net_ap_note_user_activity(void)
{
    ap_timeout_note_activity(&s_session, AP_ACTIVITY_USER, now_ms());
}

/* Successful save: close the AP right away, with a short grace so the
 * HTTP success response reaches the phone before the hotspot drops. */
void net_ap_exit_after_save(void)
{
    if (atomic_load(&s_ap_active)) {
        ap_timeout_schedule_exit(&s_session, now_ms(), AP_SAVE_EXIT_GRACE_MS);
        ESP_LOGI(TAG, "Config saved: closing AP setup");
    }
}

/* Net-task poll: enforce idle timeout / scheduled save exit. */
void net_ap_poll(void)
{
    if (atomic_load(&s_ap_active) && ap_timeout_expired(&s_session, now_ms())) {
        ESP_LOGI(TAG, "AP setup %s: closing (STA kept if connected)",
                 s_session.exit_pending ? "save-exit" : "5min idle timeout");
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
    if (!ssid_configured && !s_auto_suppressed) {
        atomic_store(&s_ap_active, true);
        ap_timeout_start(&s_session, true, now_ms());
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
    s_auto_suppressed = false;
    ap_timeout_stop(&s_session);
}
