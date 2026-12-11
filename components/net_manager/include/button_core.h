#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* G-09: mode-button gesture state machine (pure, host-testable).
 *
 * Daily gestures (Lin decision 7), all judged on release except factory:
 *   held < 50 ms        bounce/tap noise, ignored (50 ms debounce)
 *   50 ms .. <1.5 s     SHORT   (caller: barge-in if playing, else Wi-Fi)
 *   1.5 s .. <3 s       invalid zone, nothing happens
 *   3 s .. <10 s        WEB_TOGGLE on release (open/close Xiaozhi-Setup)
 *   held >= 10 s        FACTORY fires while still held, never Web first;
 *                       the following release is suppressed
 * Boot gesture is separate: holding the button at boot enters the Unity
 * menu (main.c); the daily machine starts in wait-release guard so that
 * same press can never fire a daily gesture or factory reset. */

#define BTN_DEBOUNCE_MS    50LL
#define BTN_SHORT_MAX_MS   1500LL
#define BTN_WEB_MIN_MS     3000LL
#define BTN_FACTORY_MS     10000LL

typedef enum {
    BTN_EVENT_NONE = 0,
    BTN_EVENT_SHORT,
    BTN_EVENT_WEB_TOGGLE,
    BTN_EVENT_FACTORY,
} btn_event_t;

typedef struct {
    bool    stable_pressed;   /* debounced level */
    bool    candidate;        /* raw level awaiting debounce */
    int64_t candidate_since;  /* when candidate first appeared */
    bool    tracking;         /* a debounced press is in progress */
    int64_t press_ms;         /* raw-change time of the press edge */
    bool    long_handled;     /* factory fired; suppress the release */
    bool    wait_release;     /* boot guard: ignore until released */
} button_core_t;

static inline void button_core_init(button_core_t *b, bool boot_pressed)
{
    if (b == NULL) return;
    b->stable_pressed = boot_pressed;
    b->candidate = boot_pressed;
    b->candidate_since = 0;
    b->tracking = false;
    b->press_ms = 0;
    b->long_handled = false;
    b->wait_release = boot_pressed;
}

/* Feed one raw sample (net task polls every 20 ms). Edge timestamps use
 * the raw-change time, so gesture durations stay accurate despite the
 * 50 ms debounce confirmation delay. */
static inline btn_event_t button_core_sample(button_core_t *b,
                                             bool raw_pressed,
                                             int64_t now_ms)
{
    if (b == NULL) return BTN_EVENT_NONE;
    if (raw_pressed != b->candidate) {
        b->candidate = raw_pressed;
        b->candidate_since = now_ms;
    }
    bool edge = false;
    if (b->candidate != b->stable_pressed &&
        (now_ms - b->candidate_since) >= BTN_DEBOUNCE_MS) {
        b->stable_pressed = b->candidate;
        edge = true;
    }
    if (b->wait_release) {
        if (edge && !b->stable_pressed) {
            b->wait_release = false; /* boot press fully released */
            b->tracking = false;
            b->long_handled = false;
        }
        return BTN_EVENT_NONE; /* boot hold never fires daily gestures */
    }
    if (edge && b->stable_pressed) {
        b->tracking = true;
        b->press_ms = b->candidate_since;
        b->long_handled = false;
        return BTN_EVENT_NONE;
    }
    if (edge && !b->stable_pressed) {
        if (!b->tracking) return BTN_EVENT_NONE;
        int64_t held_ms = b->candidate_since - b->press_ms;
        b->tracking = false;
        if (b->long_handled) { /* release after factory: no misfire */
            b->long_handled = false;
            return BTN_EVENT_NONE;
        }
        if (held_ms < BTN_DEBOUNCE_MS) return BTN_EVENT_NONE;
        if (held_ms < BTN_SHORT_MAX_MS) return BTN_EVENT_SHORT;
        if (held_ms < BTN_WEB_MIN_MS) return BTN_EVENT_NONE; /* invalid */
        if (held_ms < BTN_FACTORY_MS) return BTN_EVENT_WEB_TOGGLE;
        return BTN_EVENT_FACTORY; /* released past 10 s, no held sample */
    }
    if (b->stable_pressed && b->tracking && !b->long_handled &&
        (now_ms - b->press_ms) >= BTN_FACTORY_MS) {
        b->long_handled = true;
        return BTN_EVENT_FACTORY; /* at 10 s, without toggling Web first */
    }
    return BTN_EVENT_NONE;
}

/* T-06-02 boot gesture: held continuously >300 ms from boot enters
 * the Unity menu. Bounce gaps <50 ms do not restart the hold; a
 * settled release (>=50 ms) or 300 ms with no press at all settles
 * as a normal boot, so normal boot is not delayed beyond the old
 * fixed 300 ms check. Pure/host-testable; main/button_controller.c
 * only samples GPIO 1 every 10 ms and feeds this. */
#define BTN_BOOT_HOLD_MS   300LL
typedef enum {
    BTN_BOOT_UNDECIDED = 0,
    BTN_BOOT_UNITY,
    BTN_BOOT_NORMAL,
} btn_boot_decision_t;
typedef struct {
    int64_t start_ms;
    int64_t press_start_ms;   /* -1 = not in a press */
    int64_t release_start_ms; /* -1 = not released after a press */
    bool    ever_pressed;
    btn_boot_decision_t decided; /* latched once settled */
} button_boot_core_t;
static inline void button_boot_core_init(button_boot_core_t *b,
                                         int64_t now_ms)
{
    if (b == NULL) return;
    b->start_ms = now_ms;
    b->press_start_ms = -1;
    b->release_start_ms = -1;
    b->ever_pressed = false;
    b->decided = BTN_BOOT_UNDECIDED;
}
static inline btn_boot_decision_t button_boot_core_sample(
    button_boot_core_t *b, bool pressed, int64_t now_ms)
{
    if (b == NULL) return BTN_BOOT_NORMAL;
    if (b->decided != BTN_BOOT_UNDECIDED) return b->decided;
    if (pressed) {
        if (b->press_start_ms < 0) {
            /* Resume the same hold after a <50 ms bounce gap. */
            if (!(b->ever_pressed && b->release_start_ms >= 0 &&
                  (now_ms - b->release_start_ms) < BTN_DEBOUNCE_MS)) {
                b->press_start_ms = now_ms;
            }
        }
        b->ever_pressed = true;
        b->release_start_ms = -1;
        if (b->press_start_ms >= 0 &&
            (now_ms - b->press_start_ms) > BTN_BOOT_HOLD_MS) {
            return b->decided = BTN_BOOT_UNITY;
        }
        return BTN_BOOT_UNDECIDED;
    }
    if (b->ever_pressed) {
        if (b->release_start_ms < 0) b->release_start_ms = now_ms;
        if ((now_ms - b->release_start_ms) >= BTN_DEBOUNCE_MS) {
            return b->decided = BTN_BOOT_NORMAL; /* settled release */
        }
        return BTN_BOOT_UNDECIDED;
    }
    if ((now_ms - b->start_ms) >= BTN_BOOT_HOLD_MS) {
        return b->decided = BTN_BOOT_NORMAL;
    }
    return BTN_BOOT_UNDECIDED;
}
#ifdef __cplusplus
}
#endif
