/*
 * Host test for the status LED driver.
 *
 * The real status_leds.c is compiled in, against stubs for Zephyr and ZMK, so
 * the rendering logic is exercised rather than merely compiled. Frames are
 * driven by hand: the test advances the clock and calls the frame handler.
 */

#include <stdio.h>
#include <stdlib.h>

#include "zmk_stubs.h"

/* --- the real driver, compiled into this test --------------------------- */

#include "../../src/status_leds.c"
#include "../../src/behavior_status_leds_garland.c"

/* --- stubs -------------------------------------------------------------- */

struct device stub_strip_device = {0};
struct led_rgb stub_last_frame[STRIP_LENGTH];
int stub_update_calls = 0;
bool stub_strip_ready = true;
bool stub_underglow_on = true;
struct zmk_led_hsb stub_underglow_colour = {.h = 0, .s = 100, .b = 100};
uint8_t stub_battery_soc = 50;
int stub_schedule_calls = 0;
int64_t stub_last_delay_ms = 0;

static int64_t fake_now = 0;

/* Set by the test before dispatching an event. */
static const struct zmk_battery_state_changed *next_battery = NULL;
static const struct zmk_ble_active_profile_changed *next_profile = NULL;
static const struct zmk_layer_state_changed *next_layer = NULL;

int64_t k_uptime_get(void) { return fake_now; }

void stub_work_reschedule(struct k_work *work, k_timeout_t delay) {
    stub_schedule_calls++;
    stub_last_delay_ms = delay;
}

void stub_work_cancel(struct k_work *work) { (void)work; }

int stub_lowprio_schedule_calls = 0;

struct k_work_q *zmk_workqueue_lowprio_work_q(void) {
    static struct k_work_q lowprio;
    return &lowprio;
}

void stub_work_reschedule_for_queue(struct k_work_q *queue, struct k_work *work,
                                    k_timeout_t delay) {
    (void)work;
    if (queue == zmk_workqueue_lowprio_work_q()) {
        stub_lowprio_schedule_calls++;
    } else {
        stub_schedule_calls++;
    }
    stub_last_delay_ms = delay;
}

int led_strip_update_rgb(const struct device *dev, struct led_rgb *pixels, size_t num_pixels) {
    stub_update_calls++;
    for (size_t i = 0; i < num_pixels && i < STRIP_LENGTH; i++) {
        stub_last_frame[i] = pixels[i];
    }
    return 0;
}

int device_is_ready(const struct device *dev) { return stub_strip_ready ? 1 : 0; }

int zmk_rgb_underglow_get_state(bool *state) {
    *state = stub_underglow_on;
    return 0;
}

struct zmk_led_hsb zmk_rgb_underglow_calc_hue(int direction) {
    struct zmk_led_hsb colour = stub_underglow_colour;
    colour.h += direction;
    return colour;
}

uint8_t zmk_battery_state_of_charge(void) { return stub_battery_soc; }

int zmk_ble_active_profile_index(void) { return 0; }

const struct zmk_battery_state_changed *as_zmk_battery_state_changed(const zmk_event_t *eh) {
    (void)eh;
    return next_battery;
}

const struct zmk_ble_active_profile_changed *
as_zmk_ble_active_profile_changed(const zmk_event_t *eh) {
    (void)eh;
    return next_profile;
}

const struct zmk_layer_state_changed *as_zmk_layer_state_changed(const zmk_event_t *eh) {
    (void)eh;
    return next_layer;
}

/* --- harness ------------------------------------------------------------ */

static int failures = 0;
static const char *current_test = "";

#define CHECK(cond, ...)                                                                       \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            failures++;                                                                        \
            printf("FAIL [%s] line %d: ", current_test, __LINE__);                             \
            printf(__VA_ARGS__);                                                               \
            printf("\n");                                                                      \
        }                                                                                      \
    } while (0)

/* Drives one frame of the driver and advances the clock past it. */
static void frame(void) {
    status_led_frame(&frame_work);
    fake_now += FRAME_INTERVAL_MS;
}

static void advance(int64_t ms) { fake_now += ms; }

static void send_battery(uint8_t level) {
    struct zmk_battery_state_changed ev = {.state_of_charge = level};
    /* On hardware the event and zmk_battery_state_of_charge() report the same
     * level, and the driver queries the latter when the key is pressed, so the
     * stub has to keep both in step. */
    stub_battery_soc = level;
    next_battery = &ev;
    next_profile = NULL;
    next_layer = NULL;
    status_leds_listener_fn(NULL);
    next_battery = NULL;
}

static void send_profile(uint8_t index) {
    struct zmk_ble_active_profile_changed ev = {.index = index};
    next_battery = NULL;
    next_profile = &ev;
    next_layer = NULL;
    status_leds_listener_fn(NULL);
    next_profile = NULL;
}

static void send_layer(uint8_t layer) {
    struct zmk_layer_state_changed ev = {.layer = layer, .state = true};
    next_battery = NULL;
    next_profile = NULL;
    next_layer = &ev;
    status_leds_listener_fn(NULL);
    next_layer = NULL;
}

static bool all_equal(struct led_rgb a, struct led_rgb b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}


static bool frame_all_dark(void) {
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (stub_last_frame[i].r || stub_last_frame[i].g || stub_last_frame[i].b) {
            return false;
        }
    }
    return true;
}

static int frame_lit_count(void) {
    int lit = 0;
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (stub_last_frame[i].r || stub_last_frame[i].g || stub_last_frame[i].b) {
            lit++;
        }
    }
    return lit;
}

/* --- cases -------------------------------------------------------------- */

static void test_idle_mirrors_underglow(void) {
    current_test = "idle mirrors underglow";
    stub_underglow_on = true;
    state.mode = STATUS_IDLE;
    state.garland = false;
    frame();
    CHECK(!frame_all_dark(), "underglow on, but the LEDs are dark");

    /* A shield with AUTO_OFF_USB switches the underglow off on battery. The
     * colour is still mirrored: going dark here would make the status LEDs
     * look broken exactly when the keyboard is used wirelessly. */
    stub_underglow_on = false;
    frame();
    CHECK(!frame_all_dark(), "underglow off, but the LEDs went dark");
    stub_underglow_on = true;
}

static void test_frames_run_on_low_priority_queue(void) {
    current_test = "frames run on the low-priority queue";
    /* A frame blocks in the SPI write. On the system queue that write would
     * sit in front of key processing and make typing stutter, so every frame
     * must be aimed at the low-priority queue instead. */
    state.mode = STATUS_IDLE;
    state.garland = false;

    int before_lowprio = stub_lowprio_schedule_calls;
    int before_system = stub_schedule_calls;
    schedule_next_frame();

    CHECK(stub_lowprio_schedule_calls > before_lowprio,
          "the next frame was not scheduled on the low-priority queue");
    CHECK(stub_schedule_calls == before_system,
          "a frame was scheduled on the system work queue");
}

static void test_idle_follows_live_colour(void) {
    current_test = "idle follows the live underglow colour";
    /* The flash parity in other tests depends on the absolute fake clock, so
     * give it back unchanged. */
    int64_t clock_before = fake_now;
    stub_underglow_on = true;
    state.mode = STATUS_IDLE;
    state.garland = false;

    /* Red underglow: the status LEDs must be red too. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 100, .b = 100};
    frame();
    struct led_rgb red = pixels[0];
    CHECK(red.r > 60, "red underglow did not make the LEDs red");
    CHECK(red.r > red.g && red.r > red.b, "red underglow did not dominate red");

    /* Green: they must follow the change, not keep the start colour. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 120, .s = 100, .b = 100};
    frame();
    struct led_rgb green = pixels[0];
    CHECK(green.g > 60, "green underglow did not make the LEDs green");
    CHECK(green.g > green.r && green.g > green.b, "green underglow did not dominate green");

    /* Blue. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 240, .s = 100, .b = 100};
    frame();
    CHECK(pixels[0].b > pixels[0].r && pixels[0].b > pixels[0].g,
          "blue underglow did not dominate blue");

    /* Saturation 0 is white whatever the hue. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 200, .s = 0, .b = 100};
    frame();
    CHECK(pixels[0].r == pixels[0].g && pixels[0].g == pixels[0].b,
          "saturation 0 did not give a neutral colour");

    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 0, .b = 0};
    fake_now = clock_before;
}

static void test_idle_brightness_capped(void) {
    current_test = "idle brightness is capped to the underglow maximum";
    int64_t clock_before = fake_now;
    stub_underglow_on = true;
    state.mode = STATUS_IDLE;
    state.garland = false;

    /* Full white is the worst case: five LEDs of it outdraw the strip. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 0, .b = 100};
    frame();
    CHECK(pixels[0].r <= UNDERGLOW_BRT_MAX * 255 / 100 + 1,
          "a capped channel came out above the cap");
    CHECK(pixels[0].r > 0, "a capped channel was scaled away to nothing");

    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 0, .b = 0};
    fake_now = clock_before;
}

static void test_live_colour_extremes(void) {
    current_test = "live colour extremes stay in range";
    int64_t clock_before = fake_now;
    stub_underglow_on = true;
    state.mode = STATUS_IDLE;
    state.garland = false;

    /* ZMK wraps hue at 360 rather than 359, so 360 must be red, not black. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 360, .s = 100, .b = 100};
    frame();
    CHECK(pixels[0].r > pixels[0].g && pixels[0].r > pixels[0].b,
          "hue 360 was not the same red as hue 0");

    /* Every hue around the circle, at full brightness, must stay lit. */
    for (int hue = 0; hue <= 360; hue += 30) {
        stub_underglow_colour = (struct zmk_led_hsb){.h = hue, .s = 100, .b = 100};
        frame();
        CHECK(pixels[0].r || pixels[0].g || pixels[0].b, "a hue came out black");
    }

    /* Saturation 0 is white, brightness 0 is black. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 0, .b = 100};
    frame();
    CHECK(pixels[0].r == 0xFF || pixels[0].r > 0x60, "saturation 0 was not bright white");

    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 100, .b = 0};
    frame();
    CHECK(frame_all_dark(), "brightness 0 was not dark");

    stub_underglow_colour = (struct zmk_led_hsb){.h = 0, .s = 0, .b = 0};
    fake_now = clock_before;
}

static void test_profile_flashes(void) {
    current_test = "profile change flashes";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(1);
    CHECK(state.mode == STATUS_PROFILE, "profile change did not start a flash");

    frame();
    CHECK(!frame_all_dark(), "first flash frame is dark, expected lit");
    advance(FLASH_MS / 2);
    frame();
    CHECK(frame_all_dark(), "second flash frame is lit, expected dark");
}

static void test_profile_flash_expires(void) {
    current_test = "profile flash expires";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(2);
    advance(FLASH_MS * 3);
    frame();
    CHECK(state.mode == STATUS_IDLE, "profile flash did not expire");

    advance(FLASH_MS);
    frame();
    CHECK(!frame_all_dark(), "after the flash, the underglow colour should return");
}

static void test_profile_colours_differ(void) {
    current_test = "each profile has its own colour";
    struct led_rgb seen[5];
    for (uint8_t i = 0; i < 5; i++) {
        seen[i] = profile_colour(i);
    }
    for (uint8_t i = 0; i < 5; i++) {
        for (uint8_t j = (uint8_t)(i + 1); j < 5; j++) {
            CHECK(!all_equal(seen[i], seen[j]), "profiles %u and %u share a colour", i, j);
        }
    }
}

static void test_battery_bar(void) {
    current_test = "battery level draws a bar";
    state.mode = STATUS_IDLE;
    state.garland = false;

    send_battery(100);
    frame();
    CHECK(frame_lit_count() == 5, "100%% should light all 5 LEDs, got %d", frame_lit_count());
    CHECK(!frame_all_dark(), "100%% frame is dark");

    /* Bands as specified: 80-100 five, 60-80 four, 40-60 three, 20-40 two,
     * and below 20 a single LED. Each boundary belongs to the band above it,
     * so 20% lights two. */
    send_battery(21);
    frame();
    CHECK(frame_lit_count() == 2, "21%% should light 2 LEDs, got %d", frame_lit_count());

    send_battery(20);
    frame();
    CHECK(frame_lit_count() == 2, "20%% is the bottom of the two-LED band, got %d",
          frame_lit_count());

    send_battery(19);
    frame();
    CHECK(frame_lit_count() == 1, "19%% should light 1 LED, got %d", frame_lit_count());

    send_battery(1);
    frame();
    CHECK(frame_lit_count() == 1, "1%% should still light 1 LED, got %d", frame_lit_count());
}

static void test_battery_low_is_red(void) {
    current_test = "low battery is red";
    state.mode = STATUS_IDLE;
    state.garland = false;

    send_battery(20);
    frame();
    CHECK(stub_last_frame[0].r > stub_last_frame[0].g, "20%% is not red");

    send_battery(80);
    frame();
    CHECK(stub_last_frame[0].g > stub_last_frame[0].r, "80%% is not green");
}

static void test_battery_unchanged_does_not_flash(void) {
    current_test = "unchanged battery does not flash";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(70);
    frame();
    state.mode = STATUS_IDLE;

    /* The same level again, as a periodic report, must not start a flash. */
    send_battery(70);
    CHECK(state.mode == STATUS_IDLE, "a repeated battery report started a flash");
}

static void test_layer_count(void) {
    current_test = "layer shown as a count";
    state.mode = STATUS_IDLE;
    state.garland = false;

    /* Each layer must be a change from the one before: the driver starts on
     * layer 0 and ignores a repeat of the layer it is already showing. */
    const uint8_t order[] = {1, 0, 2, 3, 4};
    for (size_t i = 0; i < sizeof(order); i++) {
        uint8_t layer = order[i];
        send_layer(layer);
        frame();
        CHECK(frame_lit_count() == layer + 1, "layer %u lit %d LEDs, expected %u", layer,
              frame_lit_count(), layer + 1);
        state.mode = STATUS_IDLE;
    }
}

static void test_layer_repeat_ignored(void) {
    current_test = "same layer again is ignored";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_layer(2);
    frame();
    state.mode = STATUS_IDLE;

    send_layer(2);
    CHECK(state.mode == STATUS_IDLE, "re-selecting the same layer started a flash");
}

static void test_garland_toggles(void) {
    current_test = "garland toggles";
    state.mode = STATUS_IDLE;
    state.garland = false;

    zmk_status_leds_toggle_garland();
    CHECK(state.garland, "garland did not switch on");
    CHECK(state.mode == STATUS_GARLAND, "garland mode not selected");
    CHECK(zmk_status_leds_garland_active(), "garland_active() disagrees");

    frame();
    CHECK(!frame_all_dark(), "garland is dark");

    zmk_status_leds_toggle_garland();
    CHECK(!state.garland, "garland did not switch off");
    CHECK(state.mode == STATUS_IDLE, "garland off did not return to idle");
}

static void test_garland_animates(void) {
    current_test = "garland animates";
    state.mode = STATUS_IDLE;
    state.garland = false;
    zmk_status_leds_toggle_garland();

    frame();
    struct led_rgb first[STRIP_LENGTH];
    memcpy(first, stub_last_frame, sizeof(first));

    /* The chase steps every GARLAND_STEP_MS; let it move. */
    advance(GARLAND_STEP_MS);
    frame();
    bool changed = false;
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (!all_equal(first[i], stub_last_frame[i])) {
            changed = true;
        }
    }
    CHECK(changed, "the garland did not move between frames");

    /* It must not sit still for a whole lap either. */
    bool moved_again = false;
    for (int step = 0; step < GARLAND_LAP && !moved_again; step++) {
        struct led_rgb before[STRIP_LENGTH];
        memcpy(before, stub_last_frame, sizeof(before));
        advance(GARLAND_STEP_MS);
        frame();
        for (size_t i = 0; i < STRIP_LENGTH; i++) {
            if (!all_equal(before[i], stub_last_frame[i])) {
                moved_again = true;
            }
        }
    }
    CHECK(moved_again, "the garland stopped moving");

    zmk_status_leds_toggle_garland();
}

static void test_garland_survives_status_flash(void) {
    current_test = "garland survives a status flash";
    state.mode = STATUS_IDLE;
    state.garland = false;
    zmk_status_leds_toggle_garland();
    frame();

    send_profile(3);
    CHECK(state.mode == STATUS_PROFILE, "profile flash did not interrupt the garland");
    frame();

    advance(FLASH_MS * 3);
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland was dropped by a status flash");
    CHECK(state.garland, "the garland switch was lost");

    zmk_status_leds_toggle_garland();
}

static void test_frames_rearm(void) {
    current_test = "the frame work re-arms";
    state.mode = STATUS_IDLE;
    state.garland = false;
    int before = stub_schedule_calls + stub_lowprio_schedule_calls;
    frame();
    CHECK(stub_schedule_calls + stub_lowprio_schedule_calls > before,
          "the frame handler did not schedule the next frame");
    CHECK(stub_last_delay_ms == FRAME_INTERVAL_MS, "next frame delay is %lld, expected %d",
          (long long)stub_last_delay_ms, FRAME_INTERVAL_MS);
}

static void test_hsb_to_rgb(void) {
    current_test = "hue conversion";
    /* Pure red, green and blue must come out as themselves. */
    struct led_rgb red = hsb_to_rgb((struct zmk_led_hsb){.h = 0, .s = 100, .b = 100});
    CHECK(red.r > 200 && red.g < 40 && red.b < 40, "hue 0 is not red: %u %u %u", red.r, red.g,
          red.b);

    struct led_rgb green = hsb_to_rgb((struct zmk_led_hsb){.h = 120, .s = 100, .b = 100});
    CHECK(green.g > 200 && green.r < 40 && green.b < 40, "hue 120 is not green: %u %u %u",
          green.r, green.g, green.b);

    struct led_rgb blue = hsb_to_rgb((struct zmk_led_hsb){.h = 240, .s = 100, .b = 100});
    CHECK(blue.b > 200 && blue.r < 40 && blue.g < 40, "hue 240 is not blue: %u %u %u", blue.r,
          blue.g, blue.b);

    struct led_rgb white = hsb_to_rgb((struct zmk_led_hsb){.h = 0, .s = 0, .b = 100});
    CHECK(white.r > 200 && white.g > 200 && white.b > 200, "saturation 0 is not white");

    struct led_rgb off = hsb_to_rgb((struct zmk_led_hsb){.h = 0, .s = 100, .b = 0});
    CHECK(off.r == 0 && off.g == 0 && off.b == 0, "brightness 0 is not dark");
}

static void test_no_overflow_at_extremes(void) {
    current_test = "extremes stay in range";
    /* Hue at the top of its range must not wrap to a wrong sector. */
    struct led_rgb almost = hsb_to_rgb((struct zmk_led_hsb){.h = 359, .s = 100, .b = 100});
    CHECK(almost.r > 200 && almost.b < 40, "hue 359 is not red: %u %u %u", almost.r, almost.g,
          almost.b);

    /* Zero-length strips and zero levels must not produce anything. */
    struct led_rgb dark = hsb_to_rgb((struct zmk_led_hsb){.h = 359, .s = 0, .b = 0});
    CHECK(dark.r == 0 && dark.g == 0 && dark.b == 0, "black is not black");
}

static void test_init_defers_without_strip(void) {
    current_test = "init defers without a strip";
    /* A not-ready strip must not end the driver for the session: that was the
     * original bug, and it looked exactly like a dead LED group. Init now
     * starts the frames anyway and the handler waits for the device. */
    stub_strip_ready = false;
    int before = stub_schedule_calls + stub_lowprio_schedule_calls;
    int rc = status_leds_init();
    CHECK(rc == 0, "init gave up with a strip that was not ready yet");
    CHECK(stub_schedule_calls + stub_lowprio_schedule_calls > before,
          "init did not schedule a frame when the strip was not ready");

    /* The frame handler must survive a not-ready strip without writing. */
    int writes_before = stub_update_calls;
    frame();
    CHECK(stub_update_calls == writes_before, "a frame wrote to a strip that was not ready");

    /* Once the strip is ready the next frame draws normally. */
    stub_strip_ready = true;
    frame();
    CHECK(stub_update_calls > writes_before, "no frame reached the strip after it became ready");
}

static void test_init_starts_frames(void) {
    current_test = "init starts the frames";
    stub_strip_ready = true;
    int before = stub_schedule_calls + stub_lowprio_schedule_calls;
    int rc = status_leds_init();
    CHECK(rc == 0, "init failed with a ready strip");
    CHECK(stub_schedule_calls + stub_lowprio_schedule_calls > before,
          "init did not schedule a frame");
}

static void test_colour_is_written_to_strip(void) {
    current_test = "frames reach the strip";
    state.mode = STATUS_IDLE;
    state.garland = false;
    int before = stub_update_calls;
    frame();
    CHECK(stub_update_calls > before, "the frame was never sent to the strip");
}

static void test_battery_zero_reports(void) {
    current_test = "battery at zero reports";
    /* The driver starts life believing the level is 0, so a real 0% report
     * must still flash: that is the one level the user must not miss. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.battery = 0;
    state.battery_seen = false;

    send_battery(0);
    CHECK(state.mode == STATUS_BATTERY, "a 0%% battery report did not flash");
    frame();
    CHECK(frame_lit_count() > 0, "0%% leaves the strip dark instead of warning");
}

static void test_garland_survives_counter_wrap(void) {
    current_test = "garland survives the counter wrap";
    state.mode = STATUS_GARLAND;
    state.garland = true;
    /* The chase counter is a uint32_t and runs for the life of the keyboard;
     * near its wrap it must still move and never draw outside the array. */
    state.garland_frame = 0xFFFFFFFFu - 1;
    state.garland_last = 0;

    frame();
    struct led_rgb before[STRIP_LENGTH];
    memcpy(before, stub_last_frame, sizeof(before));

    advance(GARLAND_STEP_MS);
    frame();
    bool moved = false;
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (!all_equal(before[i], stub_last_frame[i])) {
            moved = true;
        }
    }
    CHECK(moved, "the garland froze or misbehaved at the counter wrap");
    CHECK(!frame_all_dark(), "the garland went dark at the counter wrap");

    zmk_status_leds_toggle_garland();
}

static void test_layer_beyond_the_strip(void) {
    current_test = "a layer past the last LED";
    /* ZMK's layer count is not bounded by the five status LEDs; a higher
     * layer must light the whole strip, not run off the end of it. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.layer = 0;
    send_layer(9);
    frame();
    CHECK(frame_lit_count() == 5, "layer 9 lit %d LEDs, expected the whole strip",
          frame_lit_count());

    send_layer(5);
    frame();
    CHECK(frame_lit_count() == 5, "layer 5 lit %d LEDs, expected the whole strip",
          frame_lit_count());
}

static void test_percent_above_100_holds(void) {
    current_test = "a percent above 100 holds";
    /* The underglow steps its own brightness past 100 and the driver scales
     * with that, so wrapping it would dim the LEDs instead of holding full. */
    CHECK(scale(255, 200) == 255, "200%% gave %u, expected full brightness", scale(255, 200));
    CHECK(scale(255, 255) == 255, "255%% gave %u, expected full brightness", scale(255, 255));
    CHECK(scale(100, 150) == 100, "150%% gave %u, expected 100", scale(100, 150));
    CHECK(scale(255, 100) == 255, "100%% gave %u, expected 255", scale(255, 100));
    CHECK(scale(255, 0) == 0, "0%% gave %u, expected 0", scale(255, 0));
    CHECK(scale(255, 50) == 127, "50%% gave %u, expected 127", scale(255, 50));
}

static void test_scale_never_overflows_a_channel(void) {
    current_test = "scaled channels never wrap";
    /* A percent over 100 used to wrap in the cast back to a byte, so a
     * colour scaled by more than full brightness came out darker than at
     * full. Every value must hold its own brightness instead. */
    const uint8_t percents[] = {0, 1, 50, 99, 100, 101, 150, 200, 254, 255};
    for (size_t p = 0; p < sizeof(percents); p++) {
        uint8_t r = scale(255, percents[p]);
        uint8_t g = scale(180, percents[p]);
        uint8_t b = scale(7, percents[p]);
        if (percents[p] >= 100) {
            CHECK(r == 255 && g == 180 && b == 7, "percent %u changed the colour to %u/%u/%u",
                  percents[p], r, g, b);
        } else {
            CHECK(r == (uint8_t)(255u * percents[p] / 100), "percent %u scaled red to %u",
                  percents[p], r);
        }
    }
}

static void test_garland_uses_every_led(void) {
    current_test = "the garland visits every LED";
    /* Two up and three down: the chase must not skip the last LED or run
     * past the end of the strip. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_frame = 0;
    state.garland_last = 0;

    bool seen[STRIP_LEN] = {false};
    for (int step = 0; step < GARLAND_LAP; step++) {
        frame();
        for (size_t i = 0; i < STRIP_LEN; i++) {
            if (pixels[i].r || pixels[i].g || pixels[i].b) {
                seen[i] = true;
            }
        }
        advance(GARLAND_STEP_MS);
    }
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(seen[i], "LED %zu never lit during a lap", i);
    }
    zmk_status_leds_toggle_garland();
}

static void test_garland_render_is_warm(void) {
    current_test = "the garland is warm-coloured";
    /* A garland of fairy lights is warm white: every lit LED must have more
     * red than blue. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_frame = 0;
    state.garland_last = 0;
    frame();
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(pixels[i].r >= pixels[i].b, "LED %zu is not warm: r=%u b=%u", i, pixels[i].r,
              pixels[i].b);
    }
    zmk_status_leds_toggle_garland();
}

static void test_profile_index_out_of_range(void) {
    current_test = "a profile the firmware never uses still colours";
    /* ZMK has five profiles today, but the index comes from an event and the
     * driver must not run off the end of its colour table if it grows. */
    const uint8_t unusual[] = {5, 6, 99, 254, 255};
    for (size_t i = 0; i < sizeof(unusual); i++) {
        struct led_rgb c = profile_colour(unusual[i]);
        CHECK(c.r || c.g || c.b, "profile %u has no colour", unusual[i]);
    }
    /* And a flash with such an index must still be a flash, not a blank. The
     * clock is placed at the bright half of the flash and the deadline pushed
     * out, so the check does not depend on time or expiry left by an earlier
     * test. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(255);
    fake_now = FLASH_MS * 1000;
    state.mode_until = fake_now + FLASH_MS * 10;
    frame();
    CHECK(!frame_all_dark(), "an unusual profile index left the strip dark");
}

static void test_strip_length_matches_the_hardware(void) {
    current_test = "the strip length is five";
    /* Two LEDs up, three down. */
    CHECK(STRIP_LEN == 5, "STRIP_LEN is %d, expected 5", STRIP_LEN);
}

static void test_garland_key_toggles(void) {
    current_test = "the garland key toggles";
    struct zmk_behavior_binding binding = {.behavior_dev = "status_leds_garland"};
    struct zmk_behavior_binding_event event = {.position = 0, .layer = 5, .pressed = true};

    bool before = zmk_status_leds_garland_active();
    int result = garland_driver_api.binding_pressed(&binding, event);
    CHECK(result == ZMK_BEHAVIOR_OPAQUE, "pressing returned %d, expected opaque", result);
    CHECK(zmk_status_leds_garland_active() != before, "the key did not toggle the garland");

    result = garland_driver_api.binding_pressed(&binding, event);
    CHECK(result == ZMK_BEHAVIOR_OPAQUE, "a second press returned %d", result);
    CHECK(zmk_status_leds_garland_active() == before, "a second press did not toggle back");
}

static void test_garland_key_release_is_quiet(void) {
    current_test = "releasing the garland key changes nothing";
    struct zmk_behavior_binding binding = {.behavior_dev = "status_leds_garland"};
    struct zmk_behavior_binding_event event = {.position = 0, .layer = 5, .pressed = false};

    bool before = zmk_status_leds_garland_active();
    int result = garland_driver_api.binding_released(&binding, event);
    CHECK(result == ZMK_BEHAVIOR_OPAQUE, "releasing returned %d, expected opaque", result);
    CHECK(zmk_status_leds_garland_active() == before, "releasing toggled the garland");
}

static void test_garland_key_animates_the_strip(void) {
    current_test = "the garland key makes the strip move";
    struct zmk_behavior_binding binding = {.behavior_dev = "status_leds_garland"};
    struct zmk_behavior_binding_event event = {.position = 0, .layer = 5, .pressed = true};

    if (zmk_status_leds_garland_active()) {
        zmk_status_leds_toggle_garland();
    }
    state.mode = STATUS_IDLE;
    state.garland_last = 0;
    state.garland_frame = 0;

    garland_driver_api.binding_pressed(&binding, event);
    frame();
    struct led_rgb first[STRIP_LEN];
    for (size_t i = 0; i < STRIP_LEN; i++) {
        first[i] = pixels[i];
    }

    advance(GARLAND_STEP_MS);
    frame();
    bool moved = false;
    for (size_t i = 0; i < STRIP_LEN; i++) {
        if (memcmp(&first[i], &pixels[i], sizeof(first[i])) != 0) {
            moved = true;
        }
    }
    CHECK(moved, "the strip is still after a garland step");
    CHECK(zmk_status_leds_garland_active(), "the garland stopped on its own");

    zmk_status_leds_toggle_garland();
}

static void test_scale_with_empty_and_full_input(void) {
    current_test = "scale handles an empty and a full colour";
    /* A colour that is entirely off must stay off, and a full one must not
     * gain a channel from rounding. */
    CHECK(scale(0, 100) == 0, "black at 100%% became %u", scale(0, 100));
    CHECK(scale(0, 255) == 0, "black at 255%% became %u", scale(0, 255));
    CHECK(scale(255, 1) == 2, "255 at 1%% became %u, expected 2", scale(255, 1));
    CHECK(scale(1, 1) == 0, "1 at 1%% became %u, expected 0", scale(1, 1));
    CHECK(scale(3, 50) == 1, "3 at 50%% became %u, expected 1", scale(3, 50));
}

static void test_low_battery_blinks_once_a_minute(void) {
    current_test = "a low battery blinks once a minute";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(15);
    CHECK(state.mode == STATUS_BATTERY, "a battery report did not show the level");

    /* Outside the blink window the strip is not forced to a single red LED. */
    fake_now = 10000;
    state.mode = STATUS_IDLE;
    frame();
    bool quiet = frame_lit_count() != 1;

    /* Inside the blink window exactly one LED is lit, and it is red. */
    fake_now = (LOW_BATTERY_BLINK_PERIOD_MS * 3) + 400;
    state.mode = STATUS_IDLE;
    frame();
    CHECK(frame_lit_count() == 1, "the low-battery blink lit %d LEDs", frame_lit_count());
    CHECK(pixels[0].r > pixels[0].g && pixels[0].r > pixels[0].b, "the blink was not red");
    CHECK(quiet, "the blink window is the whole minute, so it never stops");
}

static void test_low_battery_blinks_during_garland(void) {
    current_test = "a low battery blinks even while the garland plays";
    send_battery(10);
    CHECK(state.battery < 20, "the test did not get the battery below 20 percent");

    zmk_status_leds_toggle_garland();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not start");

    /* Inside the blink window the garland must yield to the warning: one red
     * LED, not the travelling wave. */
    fake_now = (LOW_BATTERY_BLINK_PERIOD_MS * 5) + 400;
    frame();
    CHECK(frame_lit_count() == 1, "the garland hid the low battery warning (%d lit)",
          frame_lit_count());
    CHECK(pixels[0].r > pixels[0].g && pixels[0].r > pixels[0].b, "the warning was not red");

    /* Outside the window the garland plays as normal. */
    fake_now = (LOW_BATTERY_BLINK_PERIOD_MS * 6) + 10000;
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland stopped after the warning");

    zmk_status_leds_toggle_garland();
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(80);
}

static void test_batt_status_at_extremes(void) {
    current_test = "the battery key at 0 and 100 percent";
    state.garland = false;
    state.mode = STATUS_IDLE;

    /* Empty: still one LED, and red. A blank strip would look like a dead
     * group rather than an empty battery. */
    send_battery(0);
    state.mode = STATUS_IDLE;
    CHECK(zmk_status_leds_show_battery() == 0, "showing the battery failed at 0 percent");
    frame();
    CHECK(frame_lit_count() == 1, "0 percent lit %d LEDs", frame_lit_count());
    CHECK(pixels[0].r > pixels[0].g, "0 percent was not red");

    /* Full: all five, green. */
    send_battery(100);
    state.mode = STATUS_IDLE;
    CHECK(zmk_status_leds_show_battery() == 0, "showing the battery failed at 100 percent");
    frame();
    CHECK(frame_lit_count() == 5, "100 percent lit %d LEDs", frame_lit_count());
    CHECK(pixels[0].g > pixels[0].r, "100 percent was not green");

    /* Pressing again mid-display restarts it rather than stacking. */
    CHECK(zmk_status_leds_show_battery() == 0, "showing the battery twice failed");
    CHECK(state.mode == STATUS_BATTERY, "the second press left the battery display");
    frame();
    CHECK(state.mode == STATUS_BATTERY, "the second press cut the display short");

    state.mode = STATUS_IDLE;
    send_battery(80);
}

static void test_batt_status_returns_to_garland(void) {
    current_test = "the battery key returns to the garland";
    send_battery(90);
    state.mode = STATUS_IDLE;
    state.garland = false;

    zmk_status_leds_toggle_garland();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not start");

    /* Asking for the battery must win over the animation, but only for the
     * length of the battery display. */
    int rc = zmk_status_leds_show_battery();
    CHECK(rc == 0, "showing the battery failed");
    CHECK(state.mode == STATUS_BATTERY, "the battery key did not override the garland");
    frame();
    CHECK(pixels[0].g > pixels[0].r, "90 percent was not shown green");

    /* Once the display expires the garland resumes rather than falling back
     * to the idle colour. */
    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not resume after the battery display");

    zmk_status_leds_toggle_garland();
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(80);
}

static void test_dim_underglow_is_still_visible(void) {
    current_test = "a dim underglow still lights the status LEDs";
    /* BRT_START is 10 (about 6 of 255). Mirroring that literally left all
     * five LEDs looking dead, which is what the user reported. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.battery = 80;
    stub_underglow_on = true;
    stub_underglow_colour = (struct zmk_led_hsb){.h = 40, .s = 100, .b = 10};
    frame();
    /* Brightness 10 alone renders to about 25 of 255, which reads as "off" on
     * five small LEDs. The floor lifts it into a plainly visible range. */
    int brightest = 0;
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (pixels[i].r > brightest) {
            brightest = pixels[i].r;
        }
        if (pixels[i].g > brightest) {
            brightest = pixels[i].g;
        }
    }
    CHECK(brightest >= 64, "brightness 10 stayed at %d of 255, too dim to see", brightest);

    /* An explicit zero is the user asking for off and must stay dark. */
    stub_underglow_colour = (struct zmk_led_hsb){.h = 40, .s = 100, .b = 0};
    frame();
    CHECK(frame_all_dark(), "brightness 0 was lifted to a visible colour");
}

static void test_garland_moves_along_the_strip(void) {
    current_test = "the garland chases along the strip";
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.battery = 80;
    state.garland_last = 0;
    state.garland_frame = 0;

    bool seen[5] = {false, false, false, false, false};
    int brightest_index[12];
    for (int step = 0; step < 12; step++) {
        frame();
        int best = -1, best_value = -1;
        for (size_t i = 0; i < 5; i++) {
            if (pixels[i].r) {
                seen[i] = true;
            }
            if (pixels[i].r > best_value) {
                best_value = pixels[i].r;
                best = (int)i;
            }
        }
        brightest_index[step] = best;
        fake_now += GARLAND_STEP_MS;
    }

    for (size_t i = 0; i < 5; i++) {
        CHECK(seen[i], "the garland never lit LED %zu", i);
    }

    /* A garland travels: the brightest LED must move from step to step. The
     * old formula stepped two LEDs at a time and only shimmered in place. */
    int moves = 0;
    for (int step = 1; step < 12; step++) {
        if (brightest_index[step] != brightest_index[step - 1]) {
            moves++;
        }
    }
    CHECK(moves >= 6, "the bright spot only moved %d times in 12 steps", moves);

    state.garland = false;
    state.mode = STATUS_IDLE;
}

static void test_batt_status_shows_the_level(void) {
    current_test = "the battery key shows the level on demand";
    state.garland = false;
    state.mode = STATUS_IDLE;

    next_battery = NULL;
    stub_battery_soc = 90;
    int rc = zmk_status_leds_show_battery();
    CHECK(rc == 0, "showing the battery failed");
    CHECK(state.mode == STATUS_BATTERY, "the battery key did not switch to the battery display");
    frame();
    /* 90% is in the top band: green, and most of the strip lit. */
    CHECK(!frame_all_dark(), "the battery display was blank at 90 percent");
    CHECK(pixels[0].g > pixels[0].r, "90 percent was not shown green");

    /* It must expire back to the idle colour rather than stay forever. */
    fake_now += BATTERY_FLASH_MS + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_IDLE, "the battery display never went back to idle");
}
int main(void) {
    test_idle_mirrors_underglow();
    test_frames_run_on_low_priority_queue();
    test_idle_follows_live_colour();
    test_idle_brightness_capped();
    test_live_colour_extremes();
    test_profile_flashes();
    test_profile_flash_expires();
    test_profile_colours_differ();
    test_battery_bar();
    test_battery_low_is_red();
    test_battery_unchanged_does_not_flash();
    test_battery_zero_reports();
    test_layer_count();
    test_layer_repeat_ignored();
    test_garland_toggles();
    test_garland_animates();
    test_garland_survives_status_flash();
    test_garland_survives_counter_wrap();
    test_layer_beyond_the_strip();
    test_frames_rearm();
    test_hsb_to_rgb();
    test_no_overflow_at_extremes();
    test_init_defers_without_strip();
    test_init_starts_frames();
    test_colour_is_written_to_strip();
    test_percent_above_100_holds();
    test_scale_never_overflows_a_channel();
    test_scale_with_empty_and_full_input();
    test_profile_index_out_of_range();
    test_strip_length_matches_the_hardware();
    test_garland_uses_every_led();
    test_garland_render_is_warm();
    test_garland_key_toggles();
    test_garland_key_release_is_quiet();
    test_garland_key_animates_the_strip();

    test_dim_underglow_is_still_visible();
    test_garland_moves_along_the_strip();
    test_batt_status_shows_the_level();
    test_low_battery_blinks_once_a_minute();
    test_low_battery_blinks_during_garland();
    test_batt_status_returns_to_garland();
    test_batt_status_at_extremes();

    if (failures == 0) {
        printf("all status LED tests passed\n");
        return 0;
    }

    printf("%d check(s) failed\n", failures);
    return 1;
}

