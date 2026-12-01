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
uint32_t stub_layer_mask = 0;
struct led_rgb stub_last_frame[STRIP_LENGTH];
int stub_update_calls = 0;
bool stub_strip_ready = true;
bool stub_underglow_on = true;
struct zmk_led_hsb stub_underglow_colour = {.h = 0, .s = 100, .b = 100};
uint8_t stub_battery_soc = 50;
uint8_t stub_profile = 0;
int stub_clear_bonds_calls = 0;
int stub_clear_all_bonds_calls = 0;

void zmk_ble_clear_bonds(void) { stub_clear_bonds_calls++; }

void zmk_ble_clear_all_bonds(void) { stub_clear_all_bonds_calls++; }
int stub_schedule_calls = 0;
int64_t stub_last_delay_ms = 0;

static int64_t fake_now = 0;

/* Set by the test before dispatching an event. */
static const struct zmk_battery_state_changed *next_battery = NULL;
static const struct zmk_ble_active_profile_changed *next_profile = NULL;
static const struct zmk_layer_state_changed *next_layer = NULL;

/* The settings stub keeps the last value saved, so a test can power cycle by
 * saving, resetting the driver, then loading the value back. */
static char stub_saved_key[64];
static uint8_t stub_saved_value;
static bool stub_saved_any;
static int stub_save_count;

const char *settings_stub_handler_key;
int (*settings_stub_handler_set)(const char *name, size_t len, settings_read_cb read_cb,
                                 void *cb_arg);

int settings_save_one(const char *name, const void *value, size_t len) {
    snprintf(stub_saved_key, sizeof(stub_saved_key), "%s", name);
    stub_saved_value = (len == sizeof(uint8_t)) ? *(const uint8_t *)value : 0;
    stub_saved_any = true;
    stub_save_count++;
    return 0;
}

void settings_stub_reset(void) {
    stub_saved_key[0] = '\0';
    stub_saved_value = 0;
    stub_saved_any = false;
}

const char *settings_stub_key(void) {
    return stub_saved_any ? stub_saved_key : NULL;
}

/* Calls the driver's load handler directly, the way settings_load() would. */
static ssize_t stub_read_cb(void *cb_arg, void *data, size_t len) {
    if (len != sizeof(uint8_t)) {
        return -EINVAL;
    }
    *(uint8_t *)data = *(const uint8_t *)cb_arg;
    return sizeof(uint8_t);
}

int settings_stub_load(void) {
    if (!stub_saved_any || !settings_stub_handler_set) {
        return -ENOENT;
    }
    /* The real settings subsystem hands the handler the name relative to the
     * handler's own subtree, so "status_leds/garland/state" arrives as "state". */
    const char *name = stub_saved_key;
    size_t prefix = settings_stub_handler_key ? strlen(settings_stub_handler_key) : 0;

    if (prefix && strncmp(name, settings_stub_handler_key, prefix) == 0 && name[prefix] == '/') {
        name += prefix + 1;
    }
    return settings_stub_handler_set(name, sizeof(stub_saved_value), stub_read_cb,
                                     &stub_saved_value);
}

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

/* The profile the firmware is on right now. The driver keeps a copy of this
 * from the profile event, but the key must show what is true now, not what
 * was last reported. */
int zmk_ble_active_profile_index(void) { return stub_profile; }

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
    /* On hardware the event and the profile index agree, as the battery
     * event and zmk_battery_state_of_charge agree. */
    stub_profile = index;
    next_battery = NULL;
    next_profile = &ev;
    next_layer = NULL;
    status_leds_listener_fn(NULL);
    next_profile = NULL;
}

static void send_layer_state(uint8_t layer, bool pressed);

static void send_layer(uint8_t layer) {
    send_layer_state(layer, true);
}

static void send_layer_state(uint8_t layer, bool pressed) {
    struct zmk_layer_state_changed ev = {.layer = layer, .state = pressed};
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

/* A blinking display is legitimately dark on half its frames, so a single
 * frame cannot show that a mode works. Walk two blink periods and report
 * whether any frame drawn had a lit pixel. */
static bool model_lights_at_some_point(void) {
    int64_t saved_now = fake_now;
    bool lit = false;

    for (int step = 0; step < 4 && !lit; step++) {
        frame();
        if (!frame_all_dark()) {
            lit = true;
        }
        fake_now += FLASH_MS / 2;
    }

    fake_now = saved_now;
    return lit;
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

/* Which of the five board LEDs are lit in the last frame, bit 0 = LED 1. */
static uint8_t frame_lit_mask(void) {
    uint8_t mask = 0;
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (stub_last_frame[i].r || stub_last_frame[i].g || stub_last_frame[i].b) {
            mask |= (uint8_t)(1U << i);
        }
    }
    return mask;
}

/* --- cases -------------------------------------------------------------- */

static void test_idle_is_dark(void) {
    current_test = "idle is dark";
    state.mode = STATUS_IDLE;
    state.garland = false;
    frame();
    CHECK(frame_all_dark(), "idle should leave the LEDs off");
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

static void test_profile_flashes(void) {
    current_test = "profile change shows its LEDs";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(1);
    CHECK(state.mode == STATUS_PROFILE, "profile change did not start a display");

    frame();
    CHECK(frame_lit_count() == 2, "profile 2 lit %d LEDs, expected 2", frame_lit_count());

    /* Blink phase is absolute-clock parity, so wait for the dark half rather
     * than assuming the first frame is lit. */
    bool saw_dark = false;
    for (int i = 0; i < 8 && !saw_dark; i++) {
        advance(PROFILE_BLINK_MS);
        frame();
        saw_dark = frame_all_dark();
    }
    CHECK(saw_dark, "the profile display never blinked off");
}

/* The profile blink is 0.1 s on, 0.1 s off, counted from the press. Sampling at
 * exact offsets pins the rate; stepping a frame at a time would not. */
static void test_profile_blink_is_a_tenth(void) {
    current_test = "the profile blink is a tenth of a second";
    CHECK(PROFILE_BLINK_MS == 100, "the profile blink is %d ms, not 100", PROFILE_BLINK_MS);

    state.mode = STATUS_IDLE;
    state.garland = false;
    int64_t saved_now = fake_now;
    send_profile(1);
    int64_t start = state.blink_start;

    /* On for the first tenth, off for the second, on again for the third. */
    const int64_t at[] = {0, 99, 100, 199, 200, 299};
    const bool want[] = {true, true, false, false, true, true};
    for (size_t i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
        fake_now = start + at[i];
        status_led_frame(&frame_work);
        CHECK((frame_lit_count() > 0) == want[i], "at %d ms the profile display was %s",
              (int)at[i], frame_lit_count() > 0 ? "lit" : "dark");
    }

    /* The clock is shared with every later test, so put it back where it was
     * and leave nothing showing. */
    fake_now = saved_now;
    state.mode = STATUS_IDLE;
}

static void test_profile_flash_expires(void) {
    current_test = "profile display expires";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(2);
    advance(PROFILE_DURATION_MS);
    frame();
    CHECK(state.mode == STATUS_IDLE, "profile display did not expire");

    advance(FLASH_MS);
    frame();
    CHECK(frame_all_dark(), "after the display, the LEDs should be dark");
}

static void test_profile_positions_differ(void) {
    current_test = "each profile has its own LEDs";
    uint8_t masks[PROFILE_DISPLAYS];
    for (uint8_t i = 0; i < PROFILE_DISPLAYS; i++) {
        masks[i] = profile_led_mask[i];
    }
    for (uint8_t i = 0; i < PROFILE_DISPLAYS; i++) {
        CHECK(masks[i] != 0, "profile %u lights no LED", i);
        for (uint8_t j = (uint8_t)(i + 1); j < PROFILE_DISPLAYS; j++) {
            CHECK(masks[i] != masks[j], "profiles %u and %u light the same LEDs", i, j);
        }
    }
}

static void test_battery_bar(void) {
    current_test = "battery level draws a bar";
    state.mode = STATUS_IDLE;
    state.garland = false;

    send_battery(100);
    zmk_status_leds_show_battery();
    frame();
    CHECK(frame_lit_count() == 5, "100%% should light all 5 LEDs, got %d", frame_lit_count());
    CHECK(!frame_all_dark(), "100%% frame is dark");

    /* The bands, by which LEDs light rather than how many: all five at
     * 80-100%, LEDs 2-5 at 60-80%, LEDs 1, 2 and 5 at 40-60%, LEDs 3 and 4
     * at 20-40%, and LED 1 below that. Each boundary belongs to the band
     * above it, so 20% lights LEDs 3 and 4. */
    static const struct {
        uint8_t percent;
        uint8_t mask;
    } bands[] = {
        /* Every band's top and bottom, then an over-range reading: a value
         * above 100 still shows the top band rather than an empty strip. */
        {100, 0x1F}, {90, 0x1F}, {80, 0x1F}, {79, 0x1E}, {70, 0x1E},
        {60, 0x1E}, {59, 0x13}, {50, 0x13}, {40, 0x13}, {39, 0x0C},
        {30, 0x0C}, {21, 0x0C}, {20, 0x0C}, {19, 0x01}, {10, 0x01},
        {1, 0x01}, {0, 0x01}, {255, 0x1F},
    };

    for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) {
        send_battery(bands[i].percent);
        zmk_status_leds_show_battery();
        frame();
        CHECK(frame_lit_mask() == bands[i].mask,
              "%u%% should light mask 0x%02X, got 0x%02X", (unsigned)bands[i].percent,
              bands[i].mask, frame_lit_mask());
    }
}

static void test_battery_low_is_red(void) {
    current_test = "low battery is red";
    state.mode = STATUS_IDLE;
    state.garland = false;

    send_battery(20);
    zmk_status_leds_show_battery();
    frame();
    CHECK(stub_last_frame[2].r > stub_last_frame[2].g, "the 20%% band (LEDs 3 and 4) was not red");

    send_battery(80);
    zmk_status_leds_show_battery();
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
    current_test = "the held layers light their own LEDs";
    /* The board numbers the five LEDs 1 to 5, so the table is in those terms:
     * layer 1 shows 2 and 5, layer 2 only 3, layer 3 only 4, layer 4 shows 3
     * and 4. Nothing is drawn by a timed flash: the LEDs stay on as long as
     * the layer is held. */
    static const struct {
        uint8_t layer;
        bool lit[5];
    } cases[] = {
        {1, {false, true, false, false, true}},
        {2, {false, false, true, false, false}},
        {3, {false, false, false, true, false}},
        {4, {false, false, true, true, false}},
    };

    state.mode = STATUS_IDLE;
    state.garland = false;
    state.battery = 80;
    state.battery_seen = false;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        stub_layer_mask = 1u << cases[i].layer;
        send_layer(cases[i].layer);
        frame();
        CHECK(state.mode == STATUS_LAYER, "layer %u was not drawn at all", cases[i].layer);
        for (size_t led = 0; led < 5; led++) {
            bool lit = !all_equal(stub_last_frame[led], (struct led_rgb){0});
            CHECK(lit == cases[i].lit[led], "layer %u: board LED %u is %s, expected %s",
                  (unsigned)cases[i].layer, (unsigned)(led + 1), lit ? "lit" : "dark",
                  cases[i].lit[led] ? "lit" : "dark");
        }
    }

    stub_layer_mask = 0;
    send_layer_state(4, false);
    frame();
    CHECK(frame_all_dark(), "letting go of the layer left its LEDs on");
}

static void test_layer_stays_on_while_held(void) {
    current_test = "the layer LEDs stay on while the key is held";
    /* The old display was a 600 ms flash, so holding a key and looking again a
     * moment later showed nothing. The pattern must not expire. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    stub_layer_mask = 1u << 2;
    send_layer(2);
    frame();
    CHECK(!frame_all_dark(), "the held layer was dark at once");

    for (fake_now += 400; fake_now < 5000; fake_now += 400) {
        frame();
        CHECK(!frame_all_dark(), "the held layer went dark after %lld ms", (long long)fake_now);
        CHECK(state.mode == STATUS_LAYER, "the held layer stopped being drawn");
    }

    stub_layer_mask = 0;
    frame();
    CHECK(frame_all_dark(), "the layer LEDs stayed on after the key was released");
}

static void test_layer_twice_still_shows(void) {
    current_test = "pressing the same layer again shows it again";
    /* Reported from the board: with &mo, a second press of the same key showed
     * nothing because the display deduplicated against the last layer shown.
     * With the LEDs tied to the held layer there is nothing to deduplicate. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    stub_layer_mask = 1u << 3;
    send_layer(3);
    frame();
    CHECK(!all_equal(stub_last_frame[3], (struct led_rgb){0}), "layer 3 did not light LED 4");

    send_layer_state(3, false);
    stub_layer_mask = 0;
    frame();
    CHECK(frame_all_dark(), "layer 3 stayed lit after release");

    stub_layer_mask = 1u << 3;
    send_layer(3);
    frame();
    CHECK(!all_equal(stub_last_frame[3], (struct led_rgb){0}), "the second press showed nothing");
}

static void test_layer_colours(void) {
    current_test = "the held layer colours as shipped";
    /* -std=c11, no compound literals with designated fields are needed here. */
    struct led_rgb amber = {.r = 0x40, .g = scale(0x40, 60), .b = 0x00};
    state.mode = STATUS_IDLE;
    state.garland = false;

    stub_layer_mask = 1u << 1;
    send_layer(1);
    frame();
    CHECK(all_equal(stub_last_frame[1], amber), "board LED 2 was not the layer colour");
    CHECK(all_equal(stub_last_frame[4], amber), "board LED 5 was not the layer colour");

    stub_layer_mask = 0;
    send_layer_state(1, false);
    frame();
    CHECK(frame_all_dark(), "the layer colour stayed after release");
}

static void test_layer_and_glow_together(void) {
    current_test = "the control layer outranks a held layer";
    /* The garland is toggled from the control layer, so that layer is held at
     * the same time as a hold layer is possible; it must win, because the
     * glow is what tells the user the control layer is up. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    stub_layer_mask = (1u << 2) | (1u << 5);
    state.glow_start = fake_now;
    send_layer(5);
    frame();
    CHECK(state.mode == STATUS_GLOW, "a held layer overrode the control layer glow");

    send_layer_state(5, false);
    stub_layer_mask = 1u << 2;
    state.mode = base_mode();
    frame();
    CHECK(state.mode == STATUS_LAYER, "the held layer did not come back after the glow");
    CHECK(!all_equal(stub_last_frame[2], (struct led_rgb){0}), "layer 2's LED was not drawn");

    stub_layer_mask = 0;
    state.mode = base_mode();
    frame();
    CHECK(frame_all_dark(), "the layers stayed lit after everything was released");
}

static void test_layer_two_held(void) {
    current_test = "a higher layer clears the LEDs of a lower one";
    /* A layer key does not release the ones already down, so pressing layer 4
     * with layer 1 still held leaves both active. Only the highest may be
     * drawn: layer 1's LEDs 2 and 5 have to go out, or the strip shows a
     * pattern that belongs to no single layer. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    stub_layer_mask = 1u << 1;
    send_layer(1);
    frame();
    CHECK(!all_equal(stub_last_frame[1], (struct led_rgb){0}), "layer 1's first LED is dark");
    CHECK(!all_equal(stub_last_frame[4], (struct led_rgb){0}), "layer 1's second LED is dark");

    stub_layer_mask = (1u << 1) | (1u << 4);
    send_layer(4);
    frame();
    CHECK(!all_equal(stub_last_frame[2], (struct led_rgb){0}), "layer 4's first LED is dark");
    CHECK(!all_equal(stub_last_frame[3], (struct led_rgb){0}), "layer 4's second LED is dark");
    CHECK(all_equal(stub_last_frame[1], (struct led_rgb){0}), "layer 1's first LED stayed on under layer 4");
    CHECK(all_equal(stub_last_frame[4], (struct led_rgb){0}), "layer 1's second LED stayed on under layer 4");

    stub_layer_mask = 0;
}

static void test_layer_three_over_one(void) {
    current_test = "a layer above another clears it, not only layer 4";
    /* The same rule has to hold for a single-LED layer: layer 3 covers layer 1
     * just as layer 4 does, so 2 and 5 go dark and only LED 4 is lit. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    stub_layer_mask = 1u << 1;
    send_layer(1);
    frame();

    stub_layer_mask = (1u << 1) | (1u << 3);
    send_layer(3);
    frame();
    CHECK(!all_equal(stub_last_frame[3], (struct led_rgb){0}), "layer 3's LED is dark");
    CHECK(all_equal(stub_last_frame[1], (struct led_rgb){0}), "layer 1's first LED stayed on under layer 3");
    CHECK(all_equal(stub_last_frame[4], (struct led_rgb){0}), "layer 1's second LED stayed on under layer 3");
    CHECK(all_equal(stub_last_frame[2], (struct led_rgb){0}), "an LED no held layer owns is lit");

    /* Letting go of the higher layer hands the strip back to the one still
     * held, rather than leaving it dark or keeping the higher pattern. */
    stub_layer_mask = 1u << 1;
    send_layer_state(3, false);
    frame();
    CHECK(!all_equal(stub_last_frame[1], (struct led_rgb){0}), "layer 1's first LED did not come back");
    CHECK(!all_equal(stub_last_frame[4], (struct led_rgb){0}), "layer 1's second LED did not come back");
    CHECK(all_equal(stub_last_frame[3], (struct led_rgb){0}), "layer 3's LED stayed on after its release");

    stub_layer_mask = 0;
}

static void test_all_four_layers_held(void) {
    current_test = "all four layers held shows layer 4";
    state.mode = STATUS_IDLE;
    state.mode_until = 0;
    state.battery = 0;
    state.battery_seen = false;
    state.garland = false;
    state.glow_started = false;
    stub_layer_mask = 0;

    for (uint8_t layer = 1; layer <= 4; layer++) {
        stub_layer_mask |= (1u << layer);
        send_layer(layer);
    }
    frame();

    CHECK(state.mode == STATUS_LAYER, "no layer was drawn with all four held, mode %d", state.mode);
    for (uint8_t led = 0; led < STRIP_LEN; led++) {
        bool should_lit = (led == 2 || led == 3);
        CHECK(all_equal(stub_last_frame[led], (struct led_rgb){0}) != should_lit,
              "board LED %d is wrong with all four held", led + 1);
    }
}

static void test_battery_flash_keeps_held_layer(void) {
    current_test = "a battery flash does not lose a held layer";
    /* A battery report can arrive while a momentary layer is held. The flash
     * takes the strip for BATTERY_FLASH_MS, but the layer is still held, so
     * the pattern has to come back rather than the group falling to idle. */
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.battery_seen = true;
    state.battery = 80;

    stub_layer_mask = 1u << 2;
    send_layer(2);
    frame();
    CHECK(!all_equal(stub_last_frame[2], (struct led_rgb){0}), "layer 2 was not drawn first");

    send_battery(50);
    zmk_status_leds_show_battery(); // on demand; reports no longer flash
    frame();
    CHECK(state.mode == STATUS_BATTERY, "the battery key did not flash");
    CHECK(!frame_all_dark(), "the battery bar was dark");

    fake_now += BATTERY_FLASH_MS + 1;
    frame();
    CHECK(state.mode == STATUS_LAYER, "the held layer did not come back, mode %d", state.mode);
    CHECK(!all_equal(stub_last_frame[2], (struct led_rgb){0}), "layer 2's LED stayed dark");

    stub_layer_mask = 0;
    state.mode = base_mode();
    frame();
    CHECK(frame_all_dark(), "the layer LEDs stayed on after release");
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

    /* The palette shifts every GARLAND_STEP_MS; let it move. */
    advance(GARLAND_STEP_MS);
    frame();
    bool changed = false;
    for (size_t i = 0; i < STRIP_LENGTH; i++) {
        if (!all_equal(first[i], stub_last_frame[i])) {
            changed = true;
        }
    }
    CHECK(changed, "the garland did not move between frames");

    /* It must not sit still for the whole palette cycle either. */
    bool moved_again = false;
    for (uint32_t step = 0; step < garland_count && !moved_again; step++) {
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

    advance(PROFILE_DURATION_MS);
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
    /* No report may light the strip, not even 0%: the bar is on demand only.
     * What 0% must still do is reach the warning, so the level is recorded
     * for the low-battery blink to act on. The key covering 0% itself is
     * test_batt_status_zero_and_full. */
    int64_t saved_now = fake_now;
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.battery = 80;
    state.battery_seen = false;
    fake_now = 10000; // quiet for both warning windows

    send_battery(0);
    frame();
    CHECK(state.mode == STATUS_IDLE, "a 0%% battery report started a display");
    CHECK(frame_all_dark(), "a 0%% battery report lit the strip");
    CHECK(state.battery_seen && state.battery == 0, "the 0%% level was not recorded");

    fake_now = saved_now;
}

static void test_garland_survives_counter_wrap(void) {
    current_test = "garland survives the counter wrap";
    state.mode = STATUS_GARLAND;
    state.garland = true;
    /* The palette position is a small counter that runs for the life of the
     * keyboard; it must stay inside the palette however long it runs. */
    state.garland_position = garland_count - 1;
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
    current_test = "a layer with no pattern draws nothing";
    /* Only the four hold layers have a pattern. A higher layer, or a plain
     * &to, must not run off the end of the table or light anything. */
    state.mode = STATUS_IDLE;
    state.garland = false;

    stub_layer_mask = 1u << 9;
    frame();
    CHECK(frame_all_dark(), "layer 9 lit %d LEDs, expected nothing", frame_lit_count());

    stub_layer_mask = 1u << 5;
    frame();
    CHECK(state.mode == STATUS_GLOW || frame_all_dark(),
          "the control layer drew a bottom-layer pattern");

    stub_layer_mask = 0;
    frame();
    CHECK(frame_all_dark(), "layer 0 left LEDs lit");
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

static void test_garland_lights_every_led(void) {
    current_test = "the garland lights every LED";
    /* Two up and three down: every LED of the group must show a colour, not
     * just the ones the old chase happened to reach. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    /* A low battery blinks over the garland on purpose, so keep the battery
     * out of the way while the palette itself is under test. */
    state.battery_seen = false;

    for (uint32_t step = 0; step < garland_count; step++) {
        frame();
        for (size_t i = 0; i < STRIP_LEN; i++) {
            CHECK(pixels[i].r || pixels[i].g || pixels[i].b, "LED %zu was dark on step %d", i, step);
        }
        advance(GARLAND_STEP_MS);
    }
    zmk_status_leds_toggle_garland();
}

/* A palette string from the config, as a keyboard with a different case would
 * set it. Every case here ends by reloading the built-in default so the rest
 * of the suite keeps testing the shipped palette. */
static void test_palette_comes_from_the_config(void) {
    current_test = "the palette comes from the config";
    CHECK(parse_palette("FF0000,00FF00", strlen("FF0000,00FF00")), "a plain list was rejected");
    CHECK(garland_count == 2, "expected 2 colours, got %zu", garland_count);
    CHECK(garland_palette[0].r == 0xFF && garland_palette[0].g == 0x00 && garland_palette[0].b == 0x00,
          "the first configured colour was not red");
    CHECK(garland_palette[1].r == 0x00 && garland_palette[1].g == 0xFF && garland_palette[1].b == 0x00,
          "the second configured colour was not green");
    load_palette();
}

/* The wiring itself: load_palette() must take the colours from the configured
 * string, not from the built-in table. Running the suite with a different
 * -DCONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS must keep this passing, which is
 * what proves the value reaches the driver. */
static void test_palette_load_uses_the_config(void) {
    current_test = "load_palette takes the configured colours";

    /* Count the entries in the configured string independently of the parser,
     * so this case still bites when the config is the built-in default: a
     * load_palette() that ignores the config would leave the wrong count. */
    size_t configured = 1;
    for (const char *s = CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS; *s != '\0'; s++) {
        if (*s == ',' || *s == ' ' || *s == '\t') {
            configured++;
        }
    }

    load_palette();
    size_t loaded = garland_count;
    bool config_parses = parse_palette(CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS,
                                       strlen(CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS));
    load_palette();

    if (config_parses) {
        CHECK(loaded == configured, "load_palette gave %zu colours, the config has %zu",
              loaded, configured);
        CHECK(garland_palette[0].r == 0xFF && garland_palette[0].g == 0x00 &&
                  garland_palette[0].b == 0x00,
              "the first configured colour was not red");
    } else {
        /* A config that does not parse must leave the built-in default in
         * place, not a half-filled or empty palette. */
        CHECK(loaded == 5, "an unusable config left %zu colours, expected the 5 defaults",
              loaded);
    }
}

static void test_palette_separators(void) {
    current_test = "the palette accepts spaces and tabs";
    CHECK(parse_palette("FF0000 00FF00\t0000FF", strlen("FF0000 00FF00\t0000FF")),
          "a space and tab separated list was rejected");
    CHECK(garland_count == 3, "expected 3 colours, got %zu", garland_count);
    CHECK(garland_palette[2].b == 0xFF, "the third colour was not blue");
    load_palette();
}

static void test_palette_one_colour(void) {
    current_test = "a one colour palette shows one colour";
    CHECK(parse_palette("00FFFF", 6), "a single colour was rejected");
    CHECK(garland_count == 1, "expected 1 colour, got %zu", garland_count);

    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    state.battery_seen = false;
    frame();
    /* Every LED the same colour: the position wraps inside a one colour
     * palette, which is where a divide by zero would live. */
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(pixels[i].g == pixels[0].g && pixels[i].b == pixels[0].b,
              "LED %zu differed with one palette colour", i);
    }
    CHECK(pixels[0].g > 0 && pixels[0].b > 0, "the single colour was not cyan");
    zmk_status_leds_toggle_garland();
    load_palette();
}

static void test_palette_lowercase(void) {
    current_test = "the palette accepts lower case hex";
    CHECK(parse_palette("ff0000", 6), "lower case hex was rejected");
    CHECK(garland_palette[0].r == 0xFF, "lower case ff did not read as 255");
    load_palette();
}

static void test_palette_max_colours(void) {
    current_test = "the palette takes sixteen colours";
    /* Sixteen is the array bound; one more must be refused rather than
     * writing past it. */
    CHECK(parse_palette("FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 "
                        "FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 00FF00",
                        16 * 7 - 1),
          "sixteen colours were rejected");
    CHECK(garland_count == 16, "expected 16 colours, got %zu", garland_count);
    CHECK(!parse_palette("FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 "
                         "FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 FF0000 00FF00",
                         17 * 7 - 1),
          "seventeen colours were accepted");
    load_palette();
}

static void test_palette_rejects_bad_config(void) {
    current_test = "a bad palette leaves the default in place";
    struct led_rgb before[GARLAND_MAX_COLOURS];
    memcpy(before, garland_palette, sizeof(before));
    size_t before_count = garland_count;

    /* A typo must not leave the strip half configured: it is the only
     * indicator on the board. */
    CHECK(!parse_palette("ZZZZZZ", 6), "a non hex colour was accepted");
    CHECK(!parse_palette("FF00", 4), "a truncated colour was accepted");
    CHECK(!parse_palette("", 0), "an empty list was accepted");
    CHECK(!parse_palette("FF0000,ZZZZZZ", strlen("FF0000,ZZZZZZ")),
          "junk after a good colour was accepted");
    CHECK(!parse_palette("FF0000,00FF00,0000FF,00FFFF,00FF00,FF0000,00FF00,0000FF,"
                         "00FFFF,00FF00,FF0000,00FF00,0000FF,00FFFF,00FF00,FF0000,"
                         "00FF00",
                         strlen("FF0000,00FF00,0000FF,00FFFF,00FF00,FF0000,00FF00,0000FF,"
                                "00FFFF,00FF00,FF0000,00FF00,0000FF,00FFFF,00FF00,FF0000,"
                                "00FF00")),
          "a list longer than the array was accepted");

    CHECK(garland_count == before_count, "the palette size changed after bad input");
    CHECK(memcmp(before, garland_palette, before_count * sizeof(before[0])) == 0,
          "the palette changed after bad input");
    load_palette();
}

static void test_default_palette_order(void) {
    current_test = "the default palette is the documented order";
    load_palette();
    /* Documented in Kconfig: red, mint, blue, cyan, green. Mint next to cyan
     * is what the turquoise case cannot tell apart, so the order matters. */
    CHECK(garland_count == 5, "expected the 5 default colours, got %zu", garland_count);
    CHECK(garland_palette[0].r == 0xFF && garland_palette[0].g == 0x00, "colour 0 is not red");
    CHECK(garland_palette[1].g == 0xFF && garland_palette[1].b == 0x80, "colour 1 is not mint");
    CHECK(garland_palette[2].b == 0xFF && garland_palette[2].g == 0x00, "colour 2 is not blue");
    CHECK(garland_palette[3].g == 0xFF && garland_palette[3].b == 0xFF, "colour 3 is not cyan");
    CHECK(garland_palette[4].g == 0xFF && garland_palette[4].b == 0x00, "colour 4 is not green");
}

static void test_garland_shows_five_different_colours(void) {
    current_test = "the garland shows five different colours at once";
    /* One palette colour per LED: five LEDs, five distinct colours. A gradient
     * or a single travelling spot would show repeated or dark LEDs instead. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    frame();
    for (size_t i = 0; i < STRIP_LEN; i++) {
        for (size_t j = i + 1; j < STRIP_LEN; j++) {
            CHECK(!all_equal(pixels[i], pixels[j]), "LEDs %zu and %zu show the same colour", i, j);
        }
    }
    zmk_status_leds_toggle_garland();
}

static void test_garland_colours_shift_each_step(void) {
    current_test = "the garland colours shift each step";
    /* Each LED takes its neighbour's colour, so after one step every LED has
     * changed and the set of colours on the strip is unchanged. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    frame();
    struct led_rgb before[STRIP_LEN];
    memcpy(before, pixels, sizeof(before));
    advance(GARLAND_STEP_MS);
    frame();

    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(!all_equal(before[i], pixels[i]), "LED %zu kept its colour", i);
        CHECK(all_equal(pixels[i], before[(i + 1) % STRIP_LEN]),
              "LED %zu did not take its neighbour's colour", i);
    }
    zmk_status_leds_toggle_garland();
}

static void test_garland_holds_colour_between_steps(void) {
    current_test = "the garland holds each colour for its step";
    /* No fade: halfway through a step every LED still shows exactly the colour
     * it had at the start of the step. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    frame();
    struct led_rgb before[STRIP_LEN];
    memcpy(before, pixels, sizeof(before));

    advance(GARLAND_STEP_MS / 2);
    frame();
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(all_equal(before[i], pixels[i]), "LED %zu faded in the middle of a step", i);
    }
    zmk_status_leds_toggle_garland();
}

static void test_garland_step_is_exactly_half_a_second(void) {
    current_test = "the garland waits exactly half a second between steps";
    /* The half second is the whole timing contract, so it is measured against
     * the literal millisecond values and not against the constant: a test
     * written with GARLAND_STEP_MS only proves the code agrees with itself and
     * would follow the constant anywhere it moved. */
    CHECK(GARLAND_STEP_MS == 500, "the garland step is %d ms, not 500", (int)GARLAND_STEP_MS);
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    /* The clock is shared with every other case; this test moves it half a
     * second, so put it back or the blink parity of later cases shifts. */
    int64_t saved_now = fake_now;
    status_led_frame(&frame_work);
    struct led_rgb before[STRIP_LEN];
    memcpy(before, pixels, sizeof(before));

    advance(499);
    status_led_frame(&frame_work);
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(all_equal(before[i], pixels[i]), "LED %zu moved before the step was up", i);
    }

    advance(1);
    status_led_frame(&frame_work);
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(!all_equal(before[i], pixels[i]), "LED %zu did not move at the step boundary", i);
    }
    zmk_status_leds_toggle_garland();
    fake_now = saved_now;
}

static void test_garland_palette_stays_distinct_after_dimming(void) {
    current_test = "every garland colour stays distinct once dimmed";
    /* The palette is scaled down to GARLAND_BRT before it reaches the strip, so
     * two entries that differ in the table could still land on the same pixel
     * values - which would show as a repeated colour on the board. Compare what
     * the strip actually receives, not the table. */
    for (uint32_t i = 0; i < garland_count; i++) {
        struct led_rgb a = garland_colour(i);
        CHECK(a.r || a.g || a.b, "palette entry %u is dark once dimmed", (unsigned)i);
        for (uint32_t j = i + 1; j < garland_count; j++) {
            CHECK(!all_equal(a, garland_colour(j)),
                  "palette entries %u and %u are the same once dimmed", (unsigned)i, (unsigned)j);
        }
    }
}

static void test_garland_keeps_mint_away_from_its_lookalikes(void) {
    current_test = "mint never sits beside cyan or green";
    /* The other tests' blink phases are tied to this clock; running frames here
     * would shift them, so put it back exactly as it was. */
    int64_t saved_now = fake_now;
    enum status_mode saved_mode = state.mode;
    bool saved_garland = state.garland;
    uint32_t saved_position = state.garland_position;
    int64_t saved_last = state.garland_last;
    /* Mint is the hardest colour to tell apart through the case - from cyan
     * first, green second. The strip shows the palette as a rotation, so a
     * phase exists for every neighbour pair in the table; the rule has to hold
     * in all of them, not just the one the keyboard boots into. */
    struct led_rgb mint = {.r = 0x00, .g = 0xFF, .b = 0x80};
    struct led_rgb cyan = {.r = 0x00, .g = 0xFF, .b = 0xFF};
    struct led_rgb green = {.r = 0x00, .g = 0xFF, .b = 0x00};

    struct led_rgb mint_px = {.r = scale(mint.r, GARLAND_BRT),
                              .g = scale(mint.g, GARLAND_BRT),
                              .b = scale(mint.b, GARLAND_BRT)};
    struct led_rgb cyan_px = {.r = scale(cyan.r, GARLAND_BRT),
                              .g = scale(cyan.g, GARLAND_BRT),
                              .b = scale(cyan.b, GARLAND_BRT)};
    struct led_rgb green_px = {.r = scale(green.r, GARLAND_BRT),
                               .g = scale(green.g, GARLAND_BRT),
                               .b = scale(green.b, GARLAND_BRT)};

    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.battery_seen = false;

    for (uint32_t phase = 0; phase < garland_count; phase++) {
        state.garland_position = phase;
        state.garland_last = fake_now; /* hold this phase for the frame */
        frame();

        for (size_t i = 0; i + 1 < STRIP_LEN; i++) {
            bool left_is_mint = all_equal(pixels[i], mint_px);
            bool right_is_mint = all_equal(pixels[i + 1], mint_px);
            if (!left_is_mint && !right_is_mint) {
                continue;
            }
            struct led_rgb other = left_is_mint ? pixels[i + 1] : pixels[i];
            CHECK(!all_equal(other, cyan_px),
                  "phase %u put mint beside cyan at LEDs %zu and %zu", (unsigned)phase, i, i + 1);
            CHECK(!all_equal(other, green_px),
                  "phase %u put mint beside green at LEDs %zu and %zu", (unsigned)phase, i, i + 1);
        }
    }

    /* And the palette must really contain the three, or the check above is
     * vacuous: an order that dropped mint would pass it. */
    bool saw_mint = false, saw_cyan = false, saw_green = false;
    for (uint32_t i = 0; i < garland_count; i++) {
        struct led_rgb c = garland_colour(i);
        saw_mint |= all_equal(c, mint_px);
        saw_cyan |= all_equal(c, cyan_px);
        saw_green |= all_equal(c, green_px);
    }
    CHECK(saw_mint && saw_cyan && saw_green,
          "the palette lost one of mint (%d), cyan (%d), green (%d)", saw_mint, saw_cyan, saw_green);

    fake_now = saved_now;
    state.mode = saved_mode;
    state.garland = saved_garland;
    state.garland_position = saved_position;
    state.garland_last = saved_last;
}

/* The rendering wraps by wrapping the counter, so the invariant has to hold for
 * the indices that wrap produces, not only for 0..4: an index at the top of the
 * uint32_t range must still put mint between red and blue. */
static void test_mint_order_holds_at_wrap_indices(void) {
    current_test = "mint keeps its neighbours at the counter wrap";
    struct led_rgb mint = {.r = 0x00, .g = 0xFF, .b = 0x80};
    struct led_rgb cyan = {.r = 0x00, .g = 0xFF, .b = 0xFF};
    struct led_rgb green = {.r = 0x00, .g = 0xFF, .b = 0x00};
    struct led_rgb red = {.r = 0xFF, .g = 0x00, .b = 0x00};
    struct led_rgb blue = {.r = 0x00, .g = 0x00, .b = 0xFF};

    struct led_rgb mint_px = {.r = scale(mint.r, GARLAND_BRT),
                              .g = scale(mint.g, GARLAND_BRT),
                              .b = scale(mint.b, GARLAND_BRT)};
    struct led_rgb cyan_px = {.r = scale(cyan.r, GARLAND_BRT),
                              .g = scale(cyan.g, GARLAND_BRT),
                              .b = scale(cyan.b, GARLAND_BRT)};
    struct led_rgb green_px = {.r = scale(green.r, GARLAND_BRT),
                               .g = scale(green.g, GARLAND_BRT),
                               .b = scale(green.b, GARLAND_BRT)};
    struct led_rgb red_px = {.r = scale(red.r, GARLAND_BRT),
                             .g = scale(red.g, GARLAND_BRT),
                             .b = scale(red.b, GARLAND_BRT)};
    struct led_rgb blue_px = {.r = scale(blue.r, GARLAND_BRT),
                              .g = scale(blue.g, GARLAND_BRT),
                              .b = scale(blue.b, GARLAND_BRT)};

    const uint32_t indices[] = {
        0, garland_count - 1, garland_count, garland_count + 1,
        1000, 1000 + garland_count,
    };

    for (size_t k = 0; k < sizeof(indices) / sizeof(indices[0]); k++) {
        for (uint32_t i = 0; i < garland_count; i++) {
            uint32_t idx = indices[k] + i;
            struct led_rgb c = garland_colour(idx);
            if (!all_equal(c, mint_px)) {
                continue;
            }
            struct led_rgb before = garland_colour(idx + garland_count - 1);
            struct led_rgb after = garland_colour(idx + 1);
            CHECK(!all_equal(before, cyan_px) && !all_equal(after, cyan_px),
                  "index %u put mint beside cyan", (unsigned)idx);
            CHECK(!all_equal(before, green_px) && !all_equal(after, green_px),
                  "index %u put mint beside green", (unsigned)idx);
            CHECK(all_equal(before, red_px) && all_equal(after, blue_px),
                  "index %u put mint between the wrong colours", (unsigned)idx);
        }
    }
}

static void test_garland_wraps_after_a_full_cycle(void) {
    current_test = "the garland returns to its first pattern";
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    frame();
    struct led_rgb first[STRIP_LEN];
    memcpy(first, pixels, sizeof(first));

    for (uint32_t step = 0; step < garland_count; step++) {
        advance(GARLAND_STEP_MS);
        frame();
    }
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(all_equal(first[i], pixels[i]), "LED %zu differs after a full cycle", i);
    }
    zmk_status_leds_toggle_garland();
}

/* The positions as shipped: blue only, so a profile is told apart by which of
 * the five LEDs are lit rather than by a colour that the case would swallow. */
static void test_profile_position_table(void) {
    current_test = "the profile positions as shipped";
    const uint8_t expect[PROFILE_DISPLAYS] = {0x01, 0x0C, 0x13, 0x1E, 0x1F};
    for (uint8_t i = 0; i < PROFILE_DISPLAYS; i++) {
        CHECK(profile_led_mask[i] == expect[i], "profile %u has mask 0x%02x, expected 0x%02x", i,
              profile_led_mask[i], expect[i]);
    }
    CHECK(expect[0] == 0x01, "profile 1 is not LED 1");
    CHECK(expect[1] == 0x0C, "profile 2 is not LEDs 3 and 4");
    CHECK(expect[2] == 0x13, "profile 3 is not LEDs 1, 2 and 5");
    CHECK(expect[3] == 0x1E, "profile 4 is not LEDs 2, 3, 4 and 5");
    CHECK(expect[4] == 0x1F, "profile 5 is not all five LEDs");
}

/* Profile 3 keeps the pair that reads best through the case and adds LED 1.
 * Spelled out separately from the table so a future renumbering of the table
 * cannot quietly drop the added LED. */
static void test_profile_three_adds_led_one(void) {
    current_test = "profile 3 lights LEDs 1, 2 and 5";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(2);
    state.blink_start = fake_now;
    frame();
    CHECK(frame_lit_count() == 3, "profile 3 lit %d LEDs, expected 3", frame_lit_count());
    CHECK(stub_last_frame[0].b > 0, "profile 3 did not light LED 1 (0-based 0)");
    CHECK(stub_last_frame[1].b > 0, "profile 3 did not light LED 2 (0-based 1)");
    CHECK(stub_last_frame[2].r == 0 && stub_last_frame[2].g == 0 && stub_last_frame[2].b == 0,
          "profile 3 wrongly lit LED 3 (0-based 2)");
    CHECK(stub_last_frame[3].r == 0 && stub_last_frame[3].g == 0 && stub_last_frame[3].b == 0,
          "profile 3 wrongly lit LED 4 (0-based 3)");
    CHECK(stub_last_frame[4].b > 0, "profile 3 did not light LED 5 (0-based 4)");
    state.mode = STATUS_IDLE;
}

/* Every profile display is the same blue. */
static void test_profile_display_is_blue(void) {
    current_test = "every profile display is blue";
    state.garland = false;
    for (uint8_t p = 0; p < PROFILE_DISPLAYS; p++) {
        state.mode = STATUS_IDLE;
        send_profile(p);
        state.blink_start = fake_now;
        frame();
        for (size_t led = 0; led < STRIP_LENGTH; led++) {
            struct led_rgb c = stub_last_frame[led];
            bool lit = c.r || c.g || c.b;
            if (!lit) {
                continue;
            }
            CHECK(c.r == 0 && c.b > 0, "profile %u lit LED %zu with rgb %u/%u/%u, expected blue", p,
                  led, c.r, c.g, c.b);
        }
    }
}

/* bt_clear double blinks the LEDs of the profile being cleared; bt_clear_all
 * blinks all five four times. Both blink 0.1 s on, 0.1 s off. */
static void test_bt_clear_double_blinks(void) {
    current_test = "the bt_clear key double blinks the profile LEDs";
    stub_profile = 2;
    state.mode = STATUS_IDLE;
    state.garland = false;
    zmk_status_leds_clear_profile();
    CHECK(state.mode == STATUS_PROFILE_CLEAR, "bt_clear did not start a display");
    CHECK(stub_clear_bonds_calls == 1, "bt_clear did not clear the bonds");

    /* Sample inside each pulse's on-window and off-window at absolute times:
     * frame() advances the clock by itself, so stepping by a blink and then
     * calling frame() would alias the period. */
    int64_t start = state.blink_start;
    int64_t period = 2 * PROFILE_BLINK_MS;
    int on_runs = 0;
    bool saw_off = false;
    for (int i = 0; i < PROFILE_CLEAR_BLINKS; i++) {
        fake_now = start + i * period + PROFILE_BLINK_MS / 2;
        status_led_frame(&frame_work);
        if (!frame_all_dark()) {
            on_runs++;
        }
        fake_now = start + i * period + PROFILE_BLINK_MS + PROFILE_BLINK_MS / 2;
        status_led_frame(&frame_work);
        if (frame_all_dark()) {
            saw_off = true;
        }
    }
    CHECK(on_runs == 2, "bt_clear lit on %d of 2 pulses", on_runs);
    CHECK(saw_off, "bt_clear never went dark between its pulses");

    /* The LEDs that blink are the ones of profile 2, which are LEDs 3 and 4. */
    stub_profile = 1;
    zmk_status_leds_clear_profile();
    start = state.blink_start;
    fake_now = start + PROFILE_BLINK_MS / 2;
    status_led_frame(&frame_work);
    int lit = frame_lit_count();
    CHECK(lit == 2, "bt_clear lit %d LEDs for profile 2, expected 2", lit);
    CHECK(stub_last_frame[2].b > 0 && stub_last_frame[3].b > 0,
          "bt_clear did not light LEDs 3 and 4 (0-based 2 and 3)");
    CHECK(stub_last_frame[0].r == 0 && stub_last_frame[0].g == 0 && stub_last_frame[0].b == 0,
          "bt_clear lit LED 1 (0-based 0), which is not part of profile 2");
}

/* Selecting a profile blinks its LEDs twice at 0.1 s on, 0.1 s off, exactly
 * like clearing the current one: the position says which profile, the count
 * says that something was selected or cleared at all. */
static void test_profile_select_blinks_twice(void) {
    current_test = "selecting a profile blinks twice";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(0);
    int64_t start = state.blink_start;
    int pulses = 0;
    bool was_lit = false;
    for (int64_t t = 0; t < PROFILE_DURATION_MS; t += FRAME_INTERVAL_MS) {
        fake_now = start + t;
        frame();
        bool lit = frame_lit_count() > 0;
        if (lit && !was_lit) {
            pulses++;
        }
        was_lit = lit;
    }
    CHECK(pulses == PROFILE_SELECT_BLINKS, "selecting a profile blinked %d times, expected %d",
          pulses, PROFILE_SELECT_BLINKS);
    CHECK(PROFILE_SELECT_BLINKS == 2, "selecting a profile blinks %d times, not twice",
          PROFILE_SELECT_BLINKS);
    CHECK(PROFILE_DURATION_MS == 400, "the profile display lasts %d ms, not two 0.1 s pulses",
          PROFILE_DURATION_MS);
}

/* The profile display ends on a dark half pulse, so the strip does not stay
 * lit after the count is over. */
static void test_profile_display_ends_dark(void) {
    current_test = "the profile display ends dark";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(1);
    fake_now = state.blink_start + PROFILE_DURATION_MS - 1;
    frame();
    CHECK(frame_lit_count() == 0, "the profile display was still lit %d ms in, at the end",
          PROFILE_DURATION_MS - 1);
    fake_now = state.blink_start + PROFILE_BLINK_MS / 2;
    frame();
    CHECK(frame_lit_count() > 0, "the profile display was dark during its first pulse");
}

/* An index past the three profiles this board has still arrives from an event,
 * so it must report something rather than index off the table or go dark. The
 * table runs on to four and five LEDs, and anything beyond shares the last. */
static void test_profile_beyond_three_still_blinks(void) {
    current_test = "a profile past the third still reports";
    const uint8_t beyond[] = {3, 4, 5, 254, 255};
    const int expected[] = {4, 5, 5, 5, 5};
    for (size_t i = 0; i < sizeof(beyond) / sizeof(beyond[0]); i++) {
        state.mode = STATUS_IDLE;
        state.garland = false;
        send_profile(beyond[i]);
        CHECK(state.mode == STATUS_PROFILE, "profile %u did not start a display", beyond[i]);
        fake_now = state.blink_start + PROFILE_BLINK_MS / 2;
        frame();
        CHECK(frame_lit_count() == expected[i], "profile %u lit %d LEDs, expected %d", beyond[i],
              frame_lit_count(), expected[i]);
    }
}

/* The count is measured from the press, so uptime must not shift the pulses:
 * a keyboard that has been on for days still blinks twice. */
static void test_profile_count_at_long_uptime(void) {
    current_test = "a profile still blinks twice after days of uptime";
    state.mode = STATUS_IDLE;
    state.garland = false;
    fake_now = 86400000LL * 30 + 12345;
    send_profile(2);
    int64_t start = state.blink_start;
    int pulses = 0;
    bool was_lit = false;
    for (int64_t t = 0; t < PROFILE_DURATION_MS; t += FRAME_INTERVAL_MS) {
        fake_now = start + t;
        frame();
        bool lit = frame_lit_count() > 0;
        if (lit && !was_lit) {
            pulses++;
        }
        was_lit = lit;
    }
    CHECK(pulses == 2, "after 30 days of uptime a profile blinked %d times, expected 2", pulses);
    CHECK(frame_lit_count() == 0, "the strip stayed lit after the count at long uptime");
}

/* Selecting a second profile while the first display is still running starts a
 * fresh count instead of inheriting the first one's phase. */
static void test_profile_select_during_a_display(void) {
    current_test = "a second profile select restarts the count";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_profile(0);
    fake_now = state.blink_start + PROFILE_DURATION_MS / 2;
    frame();
    send_profile(1);
    CHECK(state.profile == 1, "the second select did not take effect");
    int64_t start = state.blink_start;
    fake_now = start + PROFILE_BLINK_MS / 2;
    frame();
    CHECK(frame_lit_count() > 0, "the restarted count did not open lit");
    int pulses = 0;
    bool was_lit = false;
    for (int64_t t = 0; t < PROFILE_DURATION_MS; t += FRAME_INTERVAL_MS) {
        fake_now = start + t;
        frame();
        bool lit = frame_lit_count() > 0;
        if (lit && !was_lit) {
            pulses++;
        }
        was_lit = lit;
    }
    CHECK(pulses == 2, "the restarted count blinked %d times, expected 2", pulses);
}

/* Clearing profile 3 has to include LED 1, since that LED now belongs to its
 * position: the clear blink must say the same thing the select blink does. */
static void test_bt_clear_of_three_includes_led_one(void) {
    current_test = "clearing profile 3 blinks LEDs 1, 2 and 5";
    stub_profile = 2;
    state.mode = STATUS_IDLE;
    state.garland = false;
    zmk_status_leds_clear_profile();
    CHECK(state.mode == STATUS_PROFILE_CLEAR, "clearing profile 3 did not start a display");
    fake_now = state.blink_start + PROFILE_BLINK_MS / 2;
    status_led_frame(&frame_work);
    CHECK(frame_lit_count() == 3, "clearing profile 3 lit %d LEDs, expected 3", frame_lit_count());
    CHECK(stub_last_frame[0].b > 0, "clearing profile 3 did not light LED 1 (0-based 0)");
    CHECK(stub_last_frame[1].b > 0, "clearing profile 3 did not light LED 2 (0-based 1)");
    CHECK(stub_last_frame[4].b > 0, "clearing profile 3 did not light LED 5 (0-based 4)");
    CHECK(stub_last_frame[2].b == 0 && stub_last_frame[3].b == 0,
          "clearing profile 3 lit LEDs 3 or 4, which are not part of that position");
}

static void test_bt_clear_all_four_blinks(void) {
    current_test = "the bt_clear_all key blinks all five LEDs four times";
    state.mode = STATUS_IDLE;
    state.garland = false;
    zmk_status_leds_clear_all_profiles();
    CHECK(state.mode == STATUS_CLEAR_ALL, "bt_clear_all did not start a display");
    CHECK(stub_clear_all_bonds_calls == 1, "bt_clear_all did not clear the bonds");

    int on_runs = 0;
    bool was_on = false;
    int max_lit = 0;
    int64_t start = state.blink_start;
    /* Sample at absolute times, because frame() advances the clock itself. */
    for (int i = 0; i < 32; i++) {
        fake_now = start + (int64_t)i * (PROFILE_BLINK_MS / 2);
        status_led_frame(&frame_work);
        bool on = !frame_all_dark();
        int lit = frame_lit_count();
        if (lit > max_lit) {
            max_lit = lit;
        }
        if (on && !was_on) {
            on_runs++;
        }
        was_on = on;
    }
    CHECK(on_runs == 4, "bt_clear_all blinked %d times, expected 4", on_runs);
    CHECK(max_lit == (int)STRIP_LENGTH, "bt_clear_all lit %d LEDs at most, expected all five",
          max_lit);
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
    state.garland_position = 0;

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

static void test_battery_changed_does_not_flash(void) {
    current_test = "a report inside the same five percent step does not flash";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(71);
    frame();
    state.mode = STATUS_IDLE;

    /* 71 and 73 sit in the same five percent step, so the bar would be
     * pixel-for-pixel identical to the one already shown. */
    send_battery(73);
    CHECK(state.mode == STATUS_IDLE, "a change inside one step started a flash");
}

/* The glow owns the strip while the control layer is held: a battery report
 * must not take it, and the key must still be able to. */
static void test_battery_report_leaves_glow_alone(void) {
    current_test = "a battery report leaves the glow alone";
    int64_t saved_now = fake_now;

    state.mode = STATUS_IDLE;
    state.mode_until = 0;
    state.garland = false;
    state.glow_started = false;
    state.battery_seen = false;
    stub_layer_mask = 1u << 5; // the control layer is held
    fake_now = 9600;           // inside the glow's lit half-second

    send_layer_state(CONTROL_LAYER, true);
    frame();
    CHECK(state.mode == STATUS_GLOW, "the glow did not start");

    send_battery(74);
    send_battery(75); // a report that crosses a 5% boundary
    frame();
    CHECK(state.mode == STATUS_GLOW, "a battery report took the strip from the glow");
    CHECK(pixels[0].r == pixels[1].r && pixels[0].g == pixels[1].g,
          "the glow was disturbed by a battery report");

    zmk_status_leds_show_battery();
    frame();
    CHECK(state.mode == STATUS_BATTERY, "the battery key did not interrupt the glow");

    send_layer_state(CONTROL_LAYER, false);
    stub_layer_mask = 0;
    state.glow_started = false;
    state.mode = STATUS_IDLE;
    state.mode_until = 0;
    fake_now = saved_now;
}

/* The level is read from voltage, which sags with the radio and the LEDs, so
 * every periodic report can wobble across a 5% boundary — the strip used to
 * flash at random. No report may light it: the bar is on demand only. */
static void test_battery_reports_never_flash(void) {
    current_test = "battery reports never flash on their own";
    int64_t saved_now = fake_now;

    state.mode = STATUS_IDLE;
    state.mode_until = 0;
    state.garland = false;
    state.glow_started = false;
    state.battery_seen = false;
    state.battery = 80;
    stub_layer_mask = 0;
    fake_now = 9600; // quiet for both warning windows, lit for the blink

    static const uint8_t levels[] = {80, 74, 75, 99, 95, 94, 61, 60, 21, 20, 100};
    for (size_t i = 0; i < sizeof(levels); i++) {
        send_battery(levels[i]);
        frame();
        CHECK(state.mode == STATUS_IDLE, "report %d started a display, mode %d",
              levels[i], state.mode);
        CHECK(frame_all_dark(), "report %d lit the strip", levels[i]);
    }
    CHECK(state.battery_seen && state.battery == 100, "the level was not recorded");

    /* The key still shows it: the bar itself is unchanged, only its trigger. */
    zmk_status_leds_show_battery();
    frame();
    CHECK(state.mode == STATUS_BATTERY, "the battery key did not start the display");
    CHECK(frame_lit_count() == 5, "100%% did not light all 5 LEDs, got %d",
          frame_lit_count());

    state.mode = STATUS_IDLE;
    state.mode_until = 0;
    fake_now = saved_now;
}

static void test_low_battery_blinks_every_ten_minutes(void) {
    current_test = "a low battery blinks once every ten minutes";
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(15);

    /* Outside the blink window the strip is not forced to a single red LED. */
    fake_now = 10000;
    state.mode = STATUS_IDLE;
    frame();
    bool quiet = frame_lit_count() != 1;

    /* At three minutes a one-minute blink would have fired; a ten-minute one
     * must not have. This is what separates the two periods. */
    fake_now = 3 * 60000 + 400;
    state.mode = STATUS_IDLE;
    frame();
    CHECK(frame_lit_count() != 1, "the warning blinked after 3 minutes, so the period is not ten");

    /* Inside the blink window exactly one LED is lit, and it is red. */
    fake_now = (LOW_BATTERY_BLINK_PERIOD_MS * 3) + 400;
    state.mode = STATUS_IDLE;
    frame();
    CHECK(frame_lit_count() == 1, "the low-battery blink lit %d LEDs", frame_lit_count());
    CHECK(pixels[0].r > pixels[0].g && pixels[0].r > pixels[0].b, "the blink was not red");
    CHECK(quiet, "the blink window is the whole minute, so it never stops");
}

static void test_requested_bar_is_steady_while_the_warning_blinks(void) {
    current_test = "the requested bar stays steady while the warning blinks";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0; /* only the warning and the bar are in play */
    send_battery(5);          /* below 10%, so the critical double-blink is live */

    int64_t saved_now = fake_now;

    /* Park in the dark gap between the two pulses of the critical blink:
     * 800 ms into the 60 s period sits between the 600 ms pulses. */
    fake_now = 800;
    state.mode = STATUS_IDLE;
    frame();
    CHECK(frame_lit_mask() == 0x00, "the warning should own the strip in its gap, mask 0x%02X",
          (unsigned)frame_lit_mask());

    /* The same instant with the bar the user asked for on screen: the
     * warning must not interrupt a requested display, so LED 1 stays lit. */
    fake_now = 800;
    zmk_status_leds_show_battery();
    frame();
    CHECK(frame_lit_mask() == 0x01, "the warning interrupted the requested bar, mask 0x%02X",
          (unsigned)frame_lit_mask());

    fake_now = saved_now;
    state.mode = STATUS_IDLE;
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

static void test_garland_every_led_sees_every_colour(void) {
    current_test = "every LED takes every garland colour";
    /* The colours travel along the group: given a full palette cycle, each of
     * the five LEDs must have shown each of the five palette colours once. */
    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.battery = 80;
    state.garland_last = 0;
    state.garland_position = 0;

    for (uint32_t step = 0; step < garland_count; step++) {
        frame();
        for (size_t i = 0; i < STRIP_LEN; i++) {
            bool matches_palette = false;
            for (uint32_t c = 0; c < garland_count; c++) {
                if (all_equal(pixels[i], garland_colour((uint32_t)c))) {
                    matches_palette = true;
                }
            }
            CHECK(matches_palette, "LED %zu showed a colour outside the palette on step %d", i,
                  step);
            CHECK(pixels[i].r || pixels[i].g || pixels[i].b, "LED %zu was dark on step %d", i, step);
        }
        advance(GARLAND_STEP_MS);
    }

    /* After a full cycle the pattern is back where it started. */
    struct led_rgb after_cycle[STRIP_LEN];
    memcpy(after_cycle, pixels, sizeof(after_cycle));
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(all_equal(after_cycle[i], garland_colour((uint32_t)i)),
              "LED %zu is not back to its starting colour", i);
    }

    state.garland = false;
    state.mode = STATUS_IDLE;
}

static void test_bt_status_shows_the_profile(void) {
    current_test = "the profile key shows the profile on demand";
    state.garland = false;
    state.mode = STATUS_IDLE;

    /* A profile event is not needed: the key must read the profile the
     * firmware is actually on, not wait for a change to be reported. Use a
     * non-zero profile so a stale copy of the default would show up. */
    stub_profile = 2;
    int rc = zmk_status_leds_show_profile();
    CHECK(rc == 0, "showing the profile failed");
    CHECK(state.mode == STATUS_PROFILE, "the profile key did not switch to the profile display");
    CHECK(state.profile == 2, "the profile key showed profile %d, not the active one",
          state.profile);
    frame();
    /* The profile display blinks and lights only the LEDs of that profile:
     * profile 2 is board LEDs 2 and 5, which are 0-based 1 and 4. Look for the
     * blue on those over a full blink cycle rather than on LED 0. */
    bool saw_colour = false;
    for (int i = 0; i < 12 && !saw_colour; i++) {
        frame();
        if (stub_last_frame[1].b > 0 && stub_last_frame[4].b > 0 && stub_last_frame[1].r == 0 &&
            stub_last_frame[1].g == 0) {
            saw_colour = true;
        }
    }
    CHECK(saw_colour, "the profile display never showed the active profile's colour");

    /* It must blink, so the colour is recognisable as a status rather than
     * mistaken for a steady state of the strip. */
    bool saw_on = false;
    bool saw_off = false;
    for (int i = 0; i < 12; i++) {
        frame();
        if (frame_all_dark()) {
            saw_off = true;
        } else {
            saw_on = true;
        }
    }
    CHECK(saw_on, "the profile display never lit the strip");
    CHECK(saw_off, "the profile display did not blink");

    /* And it must expire back to idle rather than stay forever. */
    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_IDLE, "the profile display never went back to idle");
    CHECK(frame_all_dark(), "the profile display left the LEDs lit after expiring");
    stub_profile = 0;
}

static void test_bt_status_returns_to_garland(void) {
    current_test = "the profile key returns to the garland";
    send_battery(90);
    state.mode = STATUS_IDLE;
    state.garland = false;

    zmk_status_leds_toggle_garland();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not start");

    int rc = zmk_status_leds_show_profile();
    CHECK(rc == 0, "showing the profile failed");
    CHECK(state.mode == STATUS_PROFILE, "the profile key did not override the garland");

    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not resume after the profile display");

    zmk_status_leds_toggle_garland();
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(80);
}

static void test_bt_status_at_extremes(void) {
    current_test = "the profile key at the highest and lowest profile";
    state.garland = false;
    state.mode = STATUS_IDLE;

    /* The lowest profile. The display blinks, so sample it over a whole
     * blink rather than depending on which frame lands on the "on" half. */
    stub_profile = 0;
    CHECK(zmk_status_leds_show_profile() == 0, "showing the lowest profile failed");
    CHECK(state.profile == 0, "the profile key showed %d, not profile 0", state.profile);
    CHECK(model_lights_at_some_point(), "profile 0 never lit the strip");

    /* The highest index the firmware handles. */
    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    stub_profile = 255;
    CHECK(zmk_status_leds_show_profile() == 0, "showing an unusual profile failed");
    CHECK(state.profile == 255, "the profile key showed %d, not profile 255", state.profile);
    CHECK(model_lights_at_some_point(), "an unusual profile never lit the strip");

    /* Pressed twice in a row it must still end up back at idle, not stuck. */
    stub_profile = 1;
    zmk_status_leds_show_profile();
    zmk_status_leds_show_profile();
    CHECK(state.mode == STATUS_PROFILE, "pressing the profile key twice left the display off");
    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_IDLE, "the display never went back to idle");
    CHECK(frame_all_dark(), "the strip stayed lit after the display expired");

    stub_profile = 0;
}

static void test_layer_while_garland_resumes(void) {
    current_test = "a held layer covers the garland and release brings it back";
    state.mode = STATUS_IDLE;
    state.garland = true;
    stub_layer_mask = 1u << 3;
    send_layer(3);
    frame();
    CHECK(state.mode == STATUS_LAYER, "the layer change did not take over the strip");
    CHECK(model_lights_at_some_point(), "the layer display never lit the strip");
    /* The LEDs stay on for as long as the layer is held: no expiry. */
    fake_now += 5000;
    frame();
    CHECK(state.mode == STATUS_LAYER, "a held layer stopped being shown on its own");
    CHECK(state.garland, "the layer display switched the garland off");
    /* Releasing it hands the strip back. */
    stub_layer_mask = 0;
    send_layer_state(3, false);
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not come back after the release");
    CHECK(zmk_status_leds_garland_active(), "the garland did not resume after the release");
}

static void test_glow_while_control_layer_held(void) {
    current_test = "the control layer glows";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0;
    fake_now = 100000;
    stub_layer_mask = 1u << 5;
    state.mode = STATUS_GLOW;
    state.glow_start = fake_now;
    frame();
    CHECK(!frame_all_dark(), "the glow left the strip dark");

    struct led_rgb first[STRIP_LEN];
    for (size_t i = 0; i < STRIP_LEN; i++) {
        first[i] = pixels[i];
    }
    fake_now += 300;
    frame();
    bool moved = false;
    for (size_t i = 0; i < STRIP_LEN; i++) {
        if (memcmp(&first[i], &pixels[i], sizeof(first[i])) != 0) {
            moved = true;
        }
    }
    CHECK(moved, "the glow did not change colour over time");
    stub_layer_mask = 0;
}

/* The glow has to be timed from the press, not from clock zero: a press that
 * zeroed the start would make the first frame jump to a hue decided by the
 * uptime counter, so the colour would be different on every visit. */
static void test_glow_starts_from_the_press(void) {
    current_test = "the glow starts at the press";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0;
    state.glow_start = 0;
    fake_now = 500000;

    stub_layer_mask = 1u << 5;
    send_layer(5);

    struct led_rgb at_press[STRIP_LEN];
    frame();
    for (size_t i = 0; i < STRIP_LEN; i++) {
        at_press[i] = pixels[i];
    }

    fake_now += 50;
    frame();
    bool drifted = false;
    for (size_t i = 0; i < STRIP_LEN; i++) {
        if (memcmp(&at_press[i], &pixels[i], sizeof(at_press[i])) != 0) {
            drifted = true;
        }
    }
    CHECK(drifted, "the glow did not advance from the press");
    CHECK(state.glow_start == 500000, "the glow was not timed from the press");

    stub_layer_mask = 0;
    send_layer_state(5, false);
    CHECK(base_mode() != STATUS_GLOW, "the glow outlived the control layer");
}

static void test_control_layer_event_starts_the_glow(void) {
    current_test = "the control layer event starts the glow";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0;
    stub_layer_mask = 1u << 5;
    send_layer(5);
    CHECK(state.mode == STATUS_GLOW, "the control layer did not start the glow");

    stub_layer_mask = 0;
    send_layer(5);
    CHECK(state.mode == STATUS_IDLE, "releasing the control layer did not end the glow");
}

/* The glow puts one colour on the whole group. That is what separates it from
 * the garland, which shows a different palette colour on each LED; a glow that
 * spread its hue along the strip would look like a slow garland. */
static void test_glow_shows_one_colour(void) {
    current_test = "the glow shows one colour";
    state.mode = STATUS_GLOW;
    state.garland = false;
    state.confirm_until = 0;
    fake_now = 100000;
    stub_layer_mask = 1u << 5;
    state.glow_start = fake_now;
    frame();

    CHECK(!frame_all_dark(), "the glow left the strip dark");
    for (size_t i = 1; i < STRIP_LEN; i++) {
        CHECK(all_equal(pixels[i], pixels[0]), "LED %zu differs from LED 0, so the glow is spread over the strip", i);
    }
    stub_layer_mask = 0;
}

/* The glow and the garland must not be confusable: the glow is uniform, the
 * garland is not. Both halves are checked in one test so it cannot pass by
 * comparing a glow against a dark strip. */
static void test_glow_is_not_the_garland(void) {
    current_test = "the glow is not the garland";
    state.confirm_until = 0;
    fake_now = 100000;
    stub_layer_mask = 1u << 5;
    state.mode = STATUS_GLOW;
    state.glow_start = fake_now;
    frame();

    bool glow_uniform = true;
    for (size_t i = 1; i < STRIP_LEN; i++) {
        if (!all_equal(pixels[i], pixels[0])) {
            glow_uniform = false;
        }
    }
    CHECK(glow_uniform, "the glow was not one colour, so it cannot be told from the garland");

    state.mode = STATUS_GARLAND;
    state.garland = true;
    state.garland_position = 0;
    state.garland_last = 0;
    frame();

    bool garland_spread = false;
    for (size_t i = 1; i < STRIP_LEN; i++) {
        if (!all_equal(pixels[i], pixels[0])) {
            garland_spread = true;
        }
    }
    CHECK(garland_spread, "the garland was one colour too, so the two effects look the same");

    stub_layer_mask = 0;
    zmk_status_leds_toggle_garland();
}

/* The uniformity must not depend on the clock landing on a convenient value:
 * at clock zero, exactly on a hue wrap, and after hours of uptime the frame
 * still has to be one colour — and it must stay one colour on the frames
 * render() produces after a confirmation overlay expires, not just when
 * render_glow() is reached directly. */
static void test_glow_one_colour_at_clock_extremes(void) {
    current_test = "the glow stays one colour at clock extremes";
    const int64_t revolution_ms = 360 * 1000 / GLOW_DEG_PER_SEC;
    const int64_t samples[] = {0, revolution_ms, revolution_ms - 1, 3000000LL};

    state.confirm_until = 0;
    state.garland = false;
    stub_layer_mask = 1u << 5;
    state.mode = STATUS_GLOW;

    int lit_samples = 0;
    for (size_t s = 0; s < sizeof(samples) / sizeof(samples[0]); s++) {
        state.glow_start = 0;
        fake_now = samples[s];
        frame();

        /* The glow blinks, so a dark frame is legitimate; what must never
         * happen is the strip showing two different colours at once. */
        if (!frame_all_dark()) {
            lit_samples++;
        }
        for (size_t i = 1; i < STRIP_LEN; i++) {
            CHECK(all_equal(pixels[i], pixels[0]), "LED %zu differs at %lld ms, so the glow is not one colour",
                  i, (long long)samples[s]);
        }
    }
    CHECK(lit_samples > 0, "every sampled glow frame was dark, so the uniformity check proved nothing");

    /* Combined with the confirmation overlay: once the garland confirmation
     * has expired, the frame render() falls back to must still be uniform. */
    state.confirm_until = 0;
    zmk_status_leds_toggle_garland();
    fake_now = state.confirm_until + 1;
    state.glow_start = fake_now;
    frame();

    CHECK(state.mode == STATUS_GLOW, "the glow did not come back after the confirmation");
    CHECK(!frame_all_dark(), "the glow was dark after the confirmation");
    for (size_t i = 1; i < STRIP_LEN; i++) {
        CHECK(all_equal(pixels[i], pixels[0]), "LED %zu differs after the confirmation, so the glow is not one colour",
              i);
    }

    zmk_status_leds_toggle_garland();
    stub_layer_mask = 0;
}

/* The glow sweeps 72 degrees a second, so one hue cycle takes exactly 5 s. Both
 * ends are pinned: at the old 24 degrees a second 5 s is only 120 degrees, so
 * the cycle would not come round, and at 144 degrees it would come round twice
 * as often, so half a cycle would already be a full one. */
static void test_glow_sweeps_a_cycle_in_five_seconds(void) {
    current_test = "the glow sweeps a cycle in five seconds";
    CHECK(GLOW_DEG_PER_SEC == 72, "the glow speed is %d degrees a second, not 72", GLOW_DEG_PER_SEC);

    state.confirm_until = 0;
    state.garland = false;
    stub_layer_mask = 1u << 5;
    state.mode = STATUS_GLOW;
    state.glow_start = 100000;
    fake_now = 100000;
    frame();

    struct led_rgb start[STRIP_LEN];
    for (size_t i = 0; i < STRIP_LEN; i++) {
        start[i] = pixels[i];
    }

    fake_now = 100000 + 5000;
    frame();
    for (size_t i = 0; i < STRIP_LEN; i++) {
        CHECK(all_equal(pixels[i], start[i]), "LED %zu had not come round after 5 s, so the cycle is longer than 5 s", i);
    }

    fake_now = 100000 + 2500;
    frame();
    bool half_cycle_differs = false;
    for (size_t i = 0; i < STRIP_LEN; i++) {
        if (!all_equal(pixels[i], start[i])) {
            half_cycle_differs = true;
        }
    }
    CHECK(half_cycle_differs, "half a cycle came round to the same colour, so the glow sweeps faster than 5 s a cycle");

    stub_layer_mask = 0;
}

/* Walk the whole 5 s sweep frame by frame instead of sampling a few instants.
 * Every frame must stay one colour on all five LEDs, and the colour must keep
 * moving: at 66 ms frames a 5 s cycle is about 76 frames, so it must not stall.
 * The request only named the speed; this checks the speed did not cost the
 * property that separates the glow from the garland. */
static void test_glow_holds_one_colour_across_the_whole_sweep(void) {
    current_test = "the glow holds one colour across the whole sweep";
    const int64_t step = FRAME_INTERVAL_MS;
    const int64_t revolution_ms = 360 * 1000 / GLOW_DEG_PER_SEC;

    state.confirm_until = 0;
    state.garland = false;
    stub_layer_mask = 1u << 5;
    state.mode = STATUS_GLOW;
    state.glow_start = 777777;
    fake_now = state.glow_start;
    frame();

    struct led_rgb previous[STRIP_LEN];
    memcpy(previous, pixels, sizeof(previous));

    int changes = 0;
    int lit_frames = 0;
    int64_t distinct_examined = 0;
    for (int64_t t = step; t <= revolution_ms; t += step) {
        fake_now = state.glow_start + t;
        frame();

        /* A dark frame is the blink doing its job, not a fault; only the
         * colour spread across the LEDs is a property of the glow itself. */
        if (!frame_all_dark()) {
            lit_frames++;
            if (!all_equal(pixels[0], previous[0])) {
                changes++;
            }
        }
        for (size_t i = 1; i < STRIP_LEN; i++) {
            CHECK(all_equal(pixels[i], pixels[0]),
                  "LED %zu differs from LED 0 at %lld ms, so the glow is not one colour there", i, (long long)t);
        }
        memcpy(previous, pixels, sizeof(previous));
        distinct_examined++;
    }

    CHECK(changes >= 12, "the glow only changed %d times over %lld frames, so it looks frozen",
          changes, (long long)distinct_examined);
    /* A quarter second lit in every half second is a 50% duty cycle, so over
     * the sweep the lit frames must land near half. Bounding both sides is
     * what pins the rhythm: mostly dark would mean the glow barely shows,
     * mostly lit would mean there is no blink at all. */
    CHECK(lit_frames >= distinct_examined * 2 / 5 && lit_frames <= distinct_examined * 3 / 5,
          "%d of %lld frames were lit, which is not the half-and-half of a blink",
          lit_frames, (long long)distinct_examined);

    stub_layer_mask = 0;
}

/* The glow is a 250 ms lit, 250 ms dark blink on top of the sweep. Nothing
 * else in this file pins the rhythm: the other glow tests only tolerate dark
 * frames, so a glow that was simply on would satisfy them. */
static void test_glow_blinks_a_quarter_second_on_half(void) {
    current_test = "the glow blinks a quarter second on and a quarter second off";
    stub_layer_mask = 1u << 5;
    state.mode = STATUS_GLOW;
    state.glow_start = 1000;

    /* Walk one whole second at the frame interval and record which frames are
     * lit. A quarter-on, quarter-off blink over 500 ms gives exactly two pulses
     * a second, so the transitions must happen four times in 1000 ms. */
    int transitions = 0;
    bool previous_lit = false;
    int lit_frames = 0;
    int total = 0;
    for (fake_now = state.glow_start; fake_now <= state.glow_start + 1000; fake_now += FRAME_INTERVAL_MS) {
        frame();
        bool lit = !frame_all_dark();
        if (total > 0 && lit != previous_lit) {
            transitions++;
        }
        if (lit) {
            lit_frames++;
        }
        previous_lit = lit;
        total++;
    }

    /* 1000 ms / 500 ms periods = two full pulses = four edges, plus slack for
     * where the frame grid falls. */
    CHECK(transitions >= 3 && transitions <= 5, "the glow changed between dark and lit %d times in a second, "
                                                "which is not two pulses a second",
          transitions);
    CHECK(lit_frames > 0 && lit_frames < total, "the glow was %s for the whole second, so it does not blink",
          lit_frames == 0 ? "dark" : "lit");
}

/* The blink must be timed from the press, like the sweep: a quarter second of
 * light has to be the first thing seen, never a dark half-second wait. */
static void test_the_glow_is_lit_when_the_layer_is_pressed(void) {
    current_test = "the glow is lit when the layer is pressed";

    for (int64_t offset = 0; offset < GLOW_BLINK_ON_MS; offset += 50) {
        state.glow_started = false;
        state.mode = STATUS_IDLE;
        fake_now = 4000000 + offset;
        stub_layer_mask = 1u << 5;
        send_layer_state(CONTROL_LAYER, true);
        frame();

        CHECK(state.mode == STATUS_GLOW, "the layer press did not start the glow at %lld ms", (long long)offset);
        CHECK(!frame_all_dark(), "the glow was dark %lld ms after the press, so the blink starts out of phase",
              (long long)offset);
    }
}

/* The blink edges, checked on exact milliseconds rather than on the 66 ms frame
 * grid the other glow cases use. A quarter second on and a quarter second off
 * only holds if 249 is still lit, 250 has gone dark, 499 is still dark and 500
 * is lit again; an off-by-one at either edge would otherwise slip through. */
static void test_glow_blink_edges_are_exact(void) {
    current_test = "the glow blinks on the exact quarter second";
    state.mode = STATUS_GLOW;
    state.glow_start = 1000000;

    struct {
        int64_t offset;
        bool lit;
    } const edges[] = {
        {0, true},   {1, true},    {249, true},  {250, false},
        {251, false}, {499, false}, {500, true}, {501, true},
        {749, true}, {750, false}, {999, false}, {1000, true},
    };

    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        fake_now = state.glow_start + edges[i].offset;
        status_led_frame(&frame_work);
        bool lit = !frame_all_dark();
        CHECK(lit == edges[i].lit, "at %lld ms into the glow the strip was %s, not %s",
              (long long)edges[i].offset, lit ? "lit" : "dark",
              edges[i].lit ? "lit" : "dark");

        if (lit) {
            for (size_t l = 1; l < STRIP_LENGTH; l++) {
                CHECK(all_equal(stub_last_frame[l], stub_last_frame[0]),
                      "at %lld ms LED %d differed from LED 0, so the glow is not one colour",
                      (long long)edges[i].offset, (int)l);
            }
        }
    }
}

/* A clock that goes backwards (resume from sleep, an RTC that was just set)
 * must not leave the strip dark or on a colour the sweep never reaches. A
 * negative elapsed would make the hue negative, which is not a hue at all. */
static void test_glow_survives_the_clock_going_backwards(void) {
    current_test = "the glow survives the clock going backwards";

    /* Reference: the colour the sweep shows at exactly the start instant. */
    fake_now = 9000000;
    stub_layer_mask = 1u << 5;
    state.glow_started = false;
    state.mode = STATUS_GLOW;
    state.glow_start = fake_now;
    frame();
    CHECK(!frame_all_dark(), "the glow was dark before the clock moved");
    struct led_rgb at_start = pixels[0];

    fake_now = 1000;
    frame();
    CHECK(!frame_all_dark(), "the glow went dark when the clock went backwards");
    for (size_t i = 1; i < STRIP_LENGTH; i++) {
        CHECK(all_equal(pixels[i], pixels[0]), "LED %zu differs after the clock jumped back", i);
    }
    CHECK(all_equal(pixels[0], at_start), "the glow left the sweep when the clock jumped back, not the start colour");
}

/* The garland choice has to survive a power cycle, so it is written to ZMK's
 * settings store on every toggle and read back by the load handler. */
static void test_the_garland_choice_is_saved(void) {
    current_test = "the garland choice is saved";
    state.mode = STATUS_GLOW;
    state.garland = false;
    stub_saved_any = 0;
    stub_save_count = 0;

    zmk_status_leds_toggle_garland();

    CHECK(stub_saved_any == 1, "toggling wrote %d settings, not one",
          stub_saved_any);
    CHECK(stub_saved_value == 1, "the saved value was %u, not on",
          stub_saved_value);

    zmk_status_leds_toggle_garland();

    CHECK(stub_save_count == 2, "the second toggle did not save again");
    CHECK(stub_saved_value == 0, "the saved value stayed on after a second toggle");
}

/* A power cycle: the driver's state is reset to its boot values, then the
 * settings store replays the saved value through the load handler. */
static void test_the_garland_choice_comes_back_after_a_restart(void) {
    current_test = "the garland choice comes back after a restart";
    state.mode = STATUS_GLOW;
    state.garland = false;
    stub_saved_any = 0;

    zmk_status_leds_toggle_garland();
    CHECK(state.garland, "the first toggle did not turn the garland on");

    state.garland = false;
    state.mode = STATUS_GLOW;

    CHECK(settings_stub_load() == 0, "the settings store refused the saved garland value");
    CHECK(state.garland, "the garland stayed off, so the saved choice was not restored");
    /* A restored garland that never draws is indistinguishable from off: the
     * strip has to be lit by the animation, not merely flagged. */
    fake_now = 0;
    status_led_frame(&frame_work);
    CHECK(!frame_all_dark(), "the restored garland was flagged on but the strip stayed dark");
}

/* Nothing was ever saved: the strip must boot dark, not guess. */
static void test_no_saved_garland_leaves_it_off(void) {
    current_test = "no saved garland leaves it off";
    state.garland = false;
    state.mode = STATUS_GLOW;
    stub_saved_any = false;

    CHECK(settings_stub_load() != 0, "the load handler claimed a value that was never saved");
    CHECK(!state.garland, "a missing saved value turned the garland on");
}

/* Turning it back off must also persist, so a restart keeps it off rather than
 * resurrecting the last time it was on. */
static void test_saving_the_garland_off_sticks(void) {
    current_test = "saving the garland off sticks";
    state.garland = false;
    state.mode = STATUS_GLOW;
    stub_saved_any = 0;
    stub_save_count = 0;

    zmk_status_leds_toggle_garland();
    CHECK(state.garland, "the first toggle did not turn the garland on");
    zmk_status_leds_toggle_garland();
    CHECK(!state.garland, "the second toggle did not turn the garland off");

    state.garland = true;
    CHECK(settings_stub_load() == 0, "the settings store refused the saved value");
    CHECK(!state.garland, "the saved off state did not survive the restart");
}

/* A restored garland must still step aside for the control layer, and come back
 * when the layer is released: persistence must not pin the mode. */
static void test_restored_garland_yields_to_the_glow(void) {
    current_test = "a restored garland yields to the glow";
    state.garland = false;
    state.mode = STATUS_GLOW;
    stub_saved_any = 0;

    zmk_status_leds_toggle_garland();
    state.garland = false;
    state.mode = STATUS_GLOW;
    CHECK(settings_stub_load() == 0, "the settings store refused the saved value");
    CHECK(state.garland, "the garland was not restored");

    send_layer(CONTROL_LAYER);
    CHECK(state.mode == STATUS_GLOW, "the restored garland kept the strip instead of glowing");

    send_layer_state(CONTROL_LAYER, false);
    CHECK(state.garland, "releasing the control layer forgot the restored garland");
}

static void test_two_toggles_inside_one_confirmation(void) {
    current_test = "two toggles inside one confirmation window";
    state.mode = STATUS_GLOW;
    state.garland = false;
    state.confirm_until = 0;
    state.battery = 55;
    state.battery_seen = true;
    fake_now = 300000;
    stub_layer_mask = 1u << 5;

    zmk_status_leds_toggle_garland();
    fake_now += CONFIRM_MS / 2;
    zmk_status_leds_toggle_garland();

    /* The second press wins: the garland is off again, and the confirmation
     * must restart from that press rather than keep the first one's deadline. */
    CHECK(!state.garland, "the second toggle did not turn the garland off");
    CHECK(state.confirm_mode == STATUS_IDLE, "the confirmation did not follow the last toggle");
    CHECK(state.confirm_until > fake_now, "the confirmation did not restart at the second press");

    fake_now = state.confirm_until + 1;
    frame();
    CHECK(state.mode == STATUS_GLOW, "the glow did not come back after a double toggle");
}

static void test_critical_blink_while_glow_runs(void) {
    current_test = "a critical battery blinks while the glow runs";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0;
    state.glow_start = 1000;
    state.battery = 5;
    state.battery_seen = true;
    fake_now = 600000;
    stub_layer_mask = 1u << 5;

    memset(pixels, 0, sizeof(pixels));
    fake_now += CRITICAL_BATTERY_BLINK_PERIOD_MS;
    frame();

    CHECK(frame_lit_count() == 1, "the critical blink was hidden by the glow (%d lit)",
          frame_lit_count());
    CHECK(pixels[0].r > pixels[0].g && pixels[0].r > pixels[0].b, "the critical blink was not red");
}

static void test_garland_toggle_confirms_on_the_control_layer(void) {
    current_test = "a garland toggle confirms while the control layer is held";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0;
    fake_now = 200000;
    stub_layer_mask = 1u << 5;

    zmk_status_leds_toggle_garland();
    CHECK(state.garland, "the garland did not turn on");
    CHECK(state.confirm_until > fake_now, "no confirmation window was armed");
    frame();
    CHECK(!frame_all_dark(), "the garland-on confirmation was dark");

    /* Once the window has passed the glow takes over again, and the strip is
     * lit by the glow rather than left dark. */
    fake_now = state.confirm_until + 1;
    frame();
    CHECK(state.mode == STATUS_GLOW, "the glow did not come back after the confirmation");
    CHECK(base_mode() == STATUS_GLOW, "the base mode was not the glow after the confirmation");
    CHECK(!frame_all_dark(), "the glow left the strip dark after the confirmation");

    zmk_status_leds_toggle_garland();
    CHECK(!state.garland, "the garland did not turn off");
    frame();
    CHECK(frame_all_dark(), "the garland-off confirmation was not dark");
    state.confirm_until = 0;
    stub_layer_mask = 0;
}

static void test_garland_toggle_off_layer_has_no_confirmation(void) {
    current_test = "a garland toggle away from the control layer has no confirmation";
    state.mode = STATUS_IDLE;
    state.garland = false;
    state.confirm_until = 0;
    fake_now = 300000;
    stub_layer_mask = 0;

    zmk_status_leds_toggle_garland();
    CHECK(state.garland, "the garland did not turn on");
    CHECK(state.mode == STATUS_GARLAND, "the garland did not show immediately");
    CHECK(state.confirm_until == 0, "a confirmation was armed with no control layer");
    state.garland = false;
}

static void test_garland_key_during_flash(void) {
    current_test = "the garland key during a status flash";
    state.garland = false;
    state.mode = STATUS_IDLE;
    stub_profile = 2;
    zmk_status_leds_show_profile();
    CHECK(state.mode == STATUS_PROFILE, "the profile display did not start");

    struct zmk_behavior_binding binding = {.behavior_dev = "status_leds_garland"};
    struct zmk_behavior_binding_event event = {.position = 0, .layer = 5, .pressed = true};
    garland_driver_api.binding_pressed(&binding, event);
    CHECK(state.garland, "the garland key did not switch the garland on mid-flash");

    /* The flash keeps its time, then the garland shows. */
    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.garland, "the garland did not survive the end of the flash");

    /* And off again mid-flash leaves the strip dark when the flash ends. */
    stub_profile = 3;
    zmk_status_leds_show_profile();
    garland_driver_api.binding_pressed(&binding, event);
    CHECK(!state.garland, "the garland key did not switch the garland off mid-flash");
    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(frame_all_dark(), "the strip stayed lit after the flash with the garland off");
    stub_profile = 0;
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
/* A battery report must leave the garland alone: reports are silent now, so
 * only the key may take the strip — and it must hand the garland back. */
static void test_battery_event_during_garland(void) {
    current_test = "a battery report leaves the garland alone";
    int64_t saved_now = fake_now;

    state.mode = STATUS_IDLE;
    state.garland = false;
    state.battery_seen = false;
    zmk_status_leds_toggle_garland();
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not start");

    send_battery(80);
    frame();
    CHECK(state.mode == STATUS_GARLAND, "a battery report took the strip from the garland");

    /* The key still takes it, and the garland comes back afterwards. */
    zmk_status_leds_show_battery();
    frame();
    CHECK(state.mode == STATUS_BATTERY, "the battery key did not interrupt the garland");
    CHECK(!frame_all_dark(), "the battery display was blank over the garland");
    CHECK(pixels[0].g > pixels[0].r, "80 percent was not shown green over the garland");

    advance(BATTERY_FLASH_MS + FRAME_INTERVAL_MS);
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not resume after the battery display");
    CHECK(state.garland, "the garland switch was lost by the battery display");

    /* Leave the strip idle and the clock where they were, for the cases that
     * follow. */
    zmk_status_leds_toggle_garland();
    fake_now = saved_now;
}

/* Below 10% the warning is a double blink: two short flashes a minute apart
 * from each other, rather than the single flash a battery under 20% shows. */
static void test_critical_battery_double_blinks(void) {
    current_test = "a critical battery double blinks once a minute";
    state.mode = STATUS_IDLE;
    state.garland = false;
    fake_now = 0;
    send_battery(6);
    /* The samples below are all in the blink windows of a battery this low.
     * The first one must have something to light: the warning itself. */

    /* First flash of the pair. */
    fake_now = CRITICAL_BATTERY_BLINK_PERIOD_MS + 100;
    frame();
    CHECK(frame_lit_count() == 1, "the first critical flash did not light one LED");
    CHECK(pixels[0].r > pixels[0].g && pixels[0].r > pixels[0].b,
          "the critical flash was not red");

    /* Dark between the two flashes of a pair. */
    fake_now = CRITICAL_BATTERY_BLINK_PERIOD_MS + 800;
    frame();
    CHECK(frame_lit_count() == 0, "the strip stayed lit between the two critical flashes");

    /* Second flash of the pair. */
    fake_now = CRITICAL_BATTERY_BLINK_PERIOD_MS + 1200;
    frame();
    CHECK(frame_lit_count() == 1, "the second critical flash did not light one LED");

    /* Well past the pair the strip is dark again, so this is a double blink
     * and not a longer steady warning. */
    fake_now = CRITICAL_BATTERY_BLINK_PERIOD_MS + 3000;
    frame();
    CHECK(frame_lit_count() == 0, "the critical warning stayed lit after the pair");

    state.mode = STATUS_IDLE;
    send_battery(80);
}

static void test_clear_during_garland(void);
static void test_clear_all_during_garland(void);
static void test_clear_expires_to_idle(void);

int main(void) {
    test_idle_is_dark();
    test_frames_run_on_low_priority_queue();
    test_battery_bar();
    test_battery_low_is_red();
    test_battery_unchanged_does_not_flash();
    test_battery_reports_never_flash();
    test_battery_report_leaves_glow_alone();
    test_battery_event_during_garland();
    test_battery_zero_reports();
    test_layer_count();
    test_layer_stays_on_while_held();
    test_layer_twice_still_shows();
    test_layer_colours();
    test_layer_two_held();
    test_layer_three_over_one();
    test_all_four_layers_held();
    test_battery_flash_keeps_held_layer();
    test_layer_and_glow_together();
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
    test_profile_flashes();
    test_profile_blink_is_a_tenth();
    test_profile_flash_expires();
    test_profile_positions_differ();
    test_profile_position_table();
    test_profile_three_adds_led_one();
    test_profile_select_blinks_twice();
    test_profile_display_ends_dark();
    test_profile_beyond_three_still_blinks();
    test_profile_count_at_long_uptime();
    test_profile_select_during_a_display();
    test_profile_display_is_blue();
    test_bt_clear_double_blinks();
    test_bt_clear_of_three_includes_led_one();
    test_bt_clear_all_four_blinks();
    test_strip_length_matches_the_hardware();
    test_garland_lights_every_led();
    test_palette_comes_from_the_config();
    test_palette_load_uses_the_config();
    test_palette_separators();
    test_palette_one_colour();
    test_palette_lowercase();
    test_palette_max_colours();
    test_palette_rejects_bad_config();
    test_default_palette_order();
    test_garland_shows_five_different_colours();
    test_garland_colours_shift_each_step();
    test_garland_holds_colour_between_steps();
    test_garland_step_is_exactly_half_a_second();
    test_garland_palette_stays_distinct_after_dimming();
    test_garland_keeps_mint_away_from_its_lookalikes();
    test_mint_order_holds_at_wrap_indices();
    test_garland_wraps_after_a_full_cycle();
    test_garland_key_toggles();
    test_garland_key_release_is_quiet();
    test_garland_key_animates_the_strip();

    test_garland_every_led_sees_every_colour();
    test_batt_status_shows_the_level();
    test_bt_status_shows_the_profile();
    test_bt_status_returns_to_garland();
    test_bt_status_at_extremes();
    test_layer_while_garland_resumes();
    test_glow_starts_from_the_press();
    test_glow_while_control_layer_held();
    test_glow_shows_one_colour();
    test_glow_is_not_the_garland();
    test_glow_one_colour_at_clock_extremes();
    test_control_layer_event_starts_the_glow();
    test_glow_sweeps_a_cycle_in_five_seconds();
    test_glow_holds_one_colour_across_the_whole_sweep();
    test_glow_blinks_a_quarter_second_on_half();
    test_glow_blink_edges_are_exact();
    test_glow_survives_the_clock_going_backwards();
    test_the_glow_is_lit_when_the_layer_is_pressed();
    test_two_toggles_inside_one_confirmation();
    test_the_garland_choice_is_saved();
    test_the_garland_choice_comes_back_after_a_restart();
    test_no_saved_garland_leaves_it_off();
    test_saving_the_garland_off_sticks();
    test_restored_garland_yields_to_the_glow();
    test_critical_blink_while_glow_runs();
    test_garland_toggle_confirms_on_the_control_layer();
    test_garland_toggle_off_layer_has_no_confirmation();
    test_garland_key_during_flash();
    test_low_battery_blinks_every_ten_minutes();
    test_critical_battery_double_blinks();
    test_battery_changed_does_not_flash();
    test_requested_bar_is_steady_while_the_warning_blinks();
    test_low_battery_blinks_during_garland();
    test_batt_status_returns_to_garland();
    test_batt_status_at_extremes();
    test_clear_during_garland();
    test_clear_all_during_garland();
    test_clear_expires_to_idle();

    if (failures == 0) {
        printf("all status LED tests passed\n");
        return 0;
    }

    printf("%d check(s) failed\n", failures);
    return 1;
}

static void test_clear_during_garland(void) {
    current_test = "a bt_clear blink interrupts the garland and hands it back";
    send_battery(90);
    state.mode = STATUS_IDLE;
    state.garland = false;

    zmk_status_leds_toggle_garland();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not start");

    stub_profile = 1;
    CHECK(zmk_status_leds_clear_profile() == 0, "bt_clear failed");
    CHECK(state.mode == STATUS_PROFILE_CLEAR, "bt_clear did not override the garland");

    /* During the blink the strip shows the clear, not the garland: the two
     * profiles' LED sets differ, so the garland's five colours cannot pass. */
    bool all_blue_or_dark = true;
    for (int s = 0; s < CLEAR_DURATION_MS; s += PROFILE_BLINK_MS / 2) {
        fake_now = state.blink_start + s;
        status_led_frame(&frame_work);
        for (size_t i = 0; i < STRIP_LEN; i++) {
            bool on = pixels[i].r || pixels[i].g || pixels[i].b;
            if (on && !all_equal(pixels[i], PROFILE_BLUE)) {
                all_blue_or_dark = false;
            }
        }
    }
    CHECK(all_blue_or_dark, "the garland showed through the bt_clear blink");

    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not resume after the bt_clear blink");

    zmk_status_leds_toggle_garland();
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(80);
}

/* BT_CLR_ALL is the same, but every LED blinks, so it must not be confused
 * with a profile's positions. */
static void test_clear_all_during_garland(void) {
    current_test = "bt_clear_all blinks all five over the garland, then hands it back";
    send_battery(90);
    state.mode = STATUS_IDLE;
    state.garland = false;

    zmk_status_leds_toggle_garland();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not start");

    CHECK(zmk_status_leds_clear_all_profiles() == 0, "bt_clear_all failed");
    CHECK(state.mode == STATUS_CLEAR_ALL, "bt_clear_all did not override the garland");

    /* Every lit frame must be all five LEDs in blue, never the garland's
     * five different colours, and never a subset. */
    bool saw_lit = false, always_all_five = true;
    for (int s = 0; s < CLEAR_ALL_DURATION_MS; s += PROFILE_BLINK_MS / 2) {
        fake_now = state.blink_start + s;
        status_led_frame(&frame_work);
        if (frame_lit_count() > 0) {
            saw_lit = true;
            if (frame_lit_count() != (int)STRIP_LEN) {
                always_all_five = false;
            }
        }
    }
    CHECK(saw_lit, "bt_clear_all never lit the strip over the garland");
    CHECK(always_all_five, "bt_clear_all lit part of the strip, not all five");

    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_GARLAND, "the garland did not resume after bt_clear_all");

    zmk_status_leds_toggle_garland();
    state.mode = STATUS_IDLE;
    state.garland = false;
    send_battery(80);
}

/* A display that outlives its window must not wedge the strip: after the
 * clear finishes the base mode is what draws again. */
static void test_clear_expires_to_idle(void) {
    current_test = "a clear blink ends and leaves the strip to the base mode";
    send_battery(90);
    state.mode = STATUS_IDLE;
    state.garland = false;

    stub_profile = 2;
    CHECK(zmk_status_leds_clear_profile() == 0, "bt_clear failed");

    fake_now = state.mode_until + FRAME_INTERVAL_MS;
    frame();
    CHECK(state.mode == STATUS_IDLE, "the clear blink did not expire to idle");
    CHECK(frame_all_dark(), "the strip was still lit after the clear expired");
}
