#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* T-05-01/T-05-02: pure AP-setup decision logic (host-testable, no ESP-IDF).
 *
 * The setup hotspot is the open (no-password) "Xiaozhi-Setup" AP running in
 * APSTA mode so an already-connected STA (and cloud traffic on it) is never
 * torn down just to open or close the hotspot:
 *  - opening AP while STA is connected  -> gentle STA->APSTA switch
 *  - closing AP while STA is connected  -> gentle APSTA->STA switch
 *  - anything else (cold start, STA config changed, STA not connected)
 *    restarts Wi-Fi in the target mode and reconnects STA if configured.
 * Exiting AP with no STA SSID configured drops Wi-Fi to NULL (the Wi-Fi
 * switch stays on; auto first-setup re-entry is suppressed by the caller
 * until the user re-enables Wi-Fi or explicitly re-enters setup). */

#define NET_AP_SETUP_SSID "Xiaozhi-Setup"
#define NET_AP_SETUP_IP   "192.168.4.1"

typedef enum {
    AP_PLAN_MODE_NULL = 0, /* Wi-Fi off, or AP exited with no STA SSID */
    AP_PLAN_MODE_STA,      /* STA only */
    AP_PLAN_MODE_APSTA,    /* setup AP + STA coexist */
} ap_plan_mode_t;

typedef enum {
    AP_STA_LINK_DOWN = 0,
    AP_STA_LINK_CONNECTING,
    AP_STA_LINK_CONNECTED,
} ap_sta_link_t;

typedef struct {
    bool          wifi_on;       /* user Wi-Fi switch */
    bool          ap_wanted;     /* setup AP requested/active (incl. auto) */
    bool          has_ssid;      /* STA SSID configured */
    ap_sta_link_t sta_link;      /* current STA link state */
    bool          sta_running;   /* Wi-Fi started with current STA config */
    bool          ap_running;    /* AP interface currently up */
    bool          sta_reconfig;  /* STA SSID/pass changed, must reconnect */
} ap_plan_input_t;

typedef struct {
    ap_plan_mode_t mode;
    bool restart_wifi;  /* stop + set mode/config + start (drops STA link) */
    bool keep_sta_link; /* gentle mode switch, STA connection preserved */
    bool connect_sta;   /* STA should (re)connect after applying */
    bool no_change;     /* already in the desired state, touch nothing */
} ap_plan_t;

static inline ap_plan_t ap_setup_plan(const ap_plan_input_t *in)
{
    ap_plan_t p = {AP_PLAN_MODE_NULL, false, false, false, false};
    if (in == NULL || !in->wifi_on) {
        p.restart_wifi = true; /* caller stops Wi-Fi / sets NULL */
        return p;
    }
    bool sta_live = in->sta_running && !in->sta_reconfig;
    if (in->ap_wanted) {
        p.mode = AP_PLAN_MODE_APSTA;
        if (sta_live && in->ap_running) {
            p.no_change = true;
            p.keep_sta_link = (in->sta_link == AP_STA_LINK_CONNECTED);
        } else if (sta_live && in->sta_link == AP_STA_LINK_CONNECTED) {
            p.keep_sta_link = true; /* STA->APSTA, cloud uninterrupted */
        } else {
            p.restart_wifi = true;
            p.connect_sta = in->has_ssid;
        }
        return p;
    }
    if (!in->has_ssid) {
        p.mode = AP_PLAN_MODE_NULL; /* AP exited, nothing for STA to join */
        p.restart_wifi = true;
        return p;
    }
    p.mode = AP_PLAN_MODE_STA;
    if (sta_live && !in->ap_running &&
        in->sta_link != AP_STA_LINK_DOWN) {
        p.no_change = true; /* connected/connecting STA, AP already down */
        p.keep_sta_link = (in->sta_link == AP_STA_LINK_CONNECTED);
    } else if (sta_live && in->sta_link == AP_STA_LINK_CONNECTED) {
        p.keep_sta_link = true; /* APSTA->STA, only the AP goes away */
    } else {
        p.restart_wifi = true;
        p.connect_sta = true;
    }
    return p;
}
/* ---- T-05-02: AP idle timeout -------------------------------------------
 * First-setup AP (no SSID yet / right after factory reset) never times
 * out. A manually opened AP closes after 5 minutes without *actual user
 * operation*; dashboard background polling must not reset the timer.
 * A successful config save closes the AP immediately (the caller may
 * schedule the exit a few hundred ms out so the HTTP response flushes
 * before the hotspot drops). Save failure keeps the AP and counts as
 * user activity. */
#define NET_AP_SETUP_TIMEOUT_MS 300000LL /* 5 minutes */

typedef enum {
    AP_ACTIVITY_USER = 0,        /* page load, save, switch, control */
    AP_ACTIVITY_DASHBOARD_POLL,  /* background /status polling: ignored */
} ap_activity_t;

typedef struct {
    bool    active;
    bool    first_setup;      /* no idle timeout */
    int64_t last_activity_ms;
    bool    exit_pending;     /* scheduled exit (save-success grace) */
    int64_t exit_at_ms;
} ap_timeout_t;

static inline void ap_timeout_start(ap_timeout_t *t, bool first_setup,
                                    int64_t now_ms)
{
    if (t == NULL) return;
    /* Re-entering while active: first-setup wins and is never downgraded
     * to a timed manual session; manual re-entry refreshes activity. */
    t->first_setup = first_setup || (t->active && t->first_setup);
    t->active = true;
    t->exit_pending = false;
    t->last_activity_ms = now_ms;
}

static inline void ap_timeout_stop(ap_timeout_t *t)
{
    if (t == NULL) return;
    t->active = false;
    t->first_setup = false;
    t->exit_pending = false;
}

static inline void ap_timeout_note_activity(ap_timeout_t *t,
                                            ap_activity_t kind,
                                            int64_t now_ms)
{
    if (t == NULL || !t->active || kind != AP_ACTIVITY_USER) return;
    t->last_activity_ms = now_ms;
}

static inline void ap_timeout_schedule_exit(ap_timeout_t *t, int64_t now_ms,
                                            int64_t delay_ms)
{
    if (t == NULL || !t->active) return;
    t->exit_pending = true;
    t->exit_at_ms = now_ms + delay_ms;
}

/* True when the AP should close now (scheduled exit reached, or manual
 * session idle for the full timeout). First-setup never idles out. */
static inline bool ap_timeout_expired(const ap_timeout_t *t, int64_t now_ms)
{
    if (t == NULL || !t->active) return false;
    if (t->exit_pending) return now_ms >= t->exit_at_ms;
    if (t->first_setup) return false;
    return (now_ms - t->last_activity_ms) >= NET_AP_SETUP_TIMEOUT_MS;
}
#ifdef __cplusplus
}
#endif
