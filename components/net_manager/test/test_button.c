#include "unity.h"
#include "net_manager.h"
#include "button_core.h"
#include "../net_manager_priv.h"

/* G-09 gesture tests. Samples are fed with a +60ms confirming sample so
 * the 50ms debounce edge lands; gesture durations use raw-change times. */
static bool s_busy;
static int  s_barge_count;
static int  s_factory_count;

static bool hook_busy(void *ctx) { (void)ctx; return s_busy; }
static void hook_barge(void *ctx) { (void)ctx; s_barge_count++; }
static void hook_factory(void *ctx) { (void)ctx; s_factory_count++; }

static void btn_reset(bool boot_pressed)
{
    s_busy = false;
    s_barge_count = 0;
    s_factory_count = 0;
    const net_manager_hooks_t hooks = {
        .is_audio_busy = hook_busy,
        .on_barge_in = hook_barge,
        .on_factory_reset = hook_factory,
    };
    net_manager_register_hooks(&hooks);
    (void)net_mode_exit_ap_setup();
    net_mode_ctrl_init(boot_pressed);
    (void)net_manager_set_wifi_enabled(true);
    net_manager_set_cloud_enabled(true);
}

static void feed(bool pressed, int64_t t_ms)
{
    net_manager_button_sample(pressed, t_ms);
    net_manager_button_sample(pressed, t_ms + 60);
}

static void press_release(int64_t start_ms, int64_t held_ms)
{
    feed(true, start_ms);
    feed(false, start_ms + held_ms);
}

TEST_CASE("G-09 short press: standby toggles Wi-Fi, playing barges in", "[net_manager]")
{
    btn_reset(false);
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    press_release(1000, 100); /* short, standby -> Wi-Fi off */
    TEST_ASSERT_FALSE(net_manager_is_wifi_enabled());
    TEST_ASSERT_EQUAL_INT(0, s_barge_count);
    press_release(2000, 1499); /* still short -> Wi-Fi on */
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    s_busy = true;
    press_release(5000, 100); /* short while playing -> barge-in only */
    TEST_ASSERT_EQUAL_INT(1, s_barge_count);
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
}

TEST_CASE("G-09 invalid zone and 3-10s Web toggle on release", "[net_manager]")
{
    btn_reset(false);
    press_release(0, 1500); /* 1.5s: invalid, no AP, no Wi-Fi toggle */
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    press_release(10000, 2999); /* still invalid */
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    feed(true, 20000);
    net_manager_button_sample(true, 25000); /* held 5s: nothing yet */
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    feed(false, 25000); /* release in 3-10s -> open Web AP */
    TEST_ASSERT_TRUE(net_mode_is_ap_setup_active());
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled()); /* release no short */
    press_release(40000, 9999); /* release at 9.999s -> close Web AP */
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
}

TEST_CASE("G-09 factory at 10s held, no Web first, release suppressed", "[net_manager]")
{
    btn_reset(false);
    feed(true, 0);
    net_manager_button_sample(true, 9999);
    TEST_ASSERT_EQUAL_INT(0, s_factory_count);
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    net_manager_button_sample(true, 10000); /* factory fires held */
    TEST_ASSERT_EQUAL_INT(1, s_factory_count);
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active()); /* Web never toggled */
    net_manager_button_sample(true, 11000);
    TEST_ASSERT_EQUAL_INT(1, s_factory_count); /* once only */
    feed(false, 12000); /* release: no short/Web misfire */
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    press_release(20000, 100); /* next gesture works normally */
    TEST_ASSERT_FALSE(net_manager_is_wifi_enabled());
}

TEST_CASE("G-09 boot hold guard separated from daily gestures", "[net_manager]")
{
    btn_reset(true); /* button held at boot: Unity gesture, not daily */
    net_manager_button_sample(true, 0);
    net_manager_button_sample(true, 15000); /* even past 10s */
    TEST_ASSERT_EQUAL_INT(0, s_factory_count);
    TEST_ASSERT_FALSE(net_mode_is_ap_setup_active());
    feed(false, 16000); /* boot release: no short-press Wi-Fi toggle */
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    press_release(20000, 100); /* daily gestures resume after release */
    TEST_ASSERT_FALSE(net_manager_is_wifi_enabled());
}

TEST_CASE("G-09 debounce: bounce and 30ms tap ignored", "[net_manager]")
{
    btn_reset(false);
    for (int i = 0; i < 20; i++) {
        net_manager_button_sample(i % 2 == 0, i * 10);
    }
    feed(false, 1000);
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    net_manager_button_sample(true, 2000);
    feed(false, 2030); /* 30ms tap */
    TEST_ASSERT_TRUE(net_manager_is_wifi_enabled());
    TEST_ASSERT_EQUAL_INT(0, s_barge_count);
}

TEST_CASE("T-06-02 boot hold >300ms Unity, settled/no press normal",
          "[net_manager]")
{
    button_boot_core_t b;
    button_boot_core_init(&b, 0);
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_UNDECIDED,
                          button_boot_core_sample(&b, true, 0));
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_UNDECIDED,
                          button_boot_core_sample(&b, true, 300));
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_UNITY,
                          button_boot_core_sample(&b, true, 301));
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_UNITY, /* latched */
                          button_boot_core_sample(&b, false, 1000));

    button_boot_core_init(&b, 0); /* bounce gap <50ms keeps the hold */
    (void)button_boot_core_sample(&b, true, 0);
    (void)button_boot_core_sample(&b, false, 200);
    (void)button_boot_core_sample(&b, true, 230);
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_UNITY,
                          button_boot_core_sample(&b, true, 301));

    button_boot_core_init(&b, 0); /* short boot press settles normal */
    (void)button_boot_core_sample(&b, true, 0);
    (void)button_boot_core_sample(&b, false, 100);
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_NORMAL,
                          button_boot_core_sample(&b, false, 150));

    button_boot_core_init(&b, 0); /* no press: normal at 300ms */
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_UNDECIDED,
                          button_boot_core_sample(&b, false, 299));
    TEST_ASSERT_EQUAL_INT(BTN_BOOT_NORMAL,
                          button_boot_core_sample(&b, false, 300));
}
