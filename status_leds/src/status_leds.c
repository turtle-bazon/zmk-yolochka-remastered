/*
 * Copyright (c) 2024 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * The status LED group is five extra WS2812 LEDs on their own data line, two
 * above the keys and three below. They mirror the underglow colour when
 * nothing else has anything to say, and flash to report the active Bluetooth
 * profile, the battery level and the active layer. The garland mode turns
 * them into a slow chase, for a Christmas tree look.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/rgb_underglow.h>
#include <zmk/status_leds.h>
#include <zmk/workqueue.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define STRIP_NODE DT_NODELABEL(status_led_strip)

#if !DT_NODE_EXISTS(STRIP_NODE)
#error "The status LED group needs a status_led_strip node in devicetree"
#endif

#define STRIP_LEN DT_PROP(STRIP_NODE, chain_length)

/* Shown when the underglow cannot report its colour at all. */
#ifdef CONFIG_ZMK_RGB_UNDERGLOW_HUE_START
#define UNDERGLOW_HUE CONFIG_ZMK_RGB_UNDERGLOW_HUE_START
#define UNDERGLOW_SAT CONFIG_ZMK_RGB_UNDERGLOW_SAT_START
#define UNDERGLOW_BRT CONFIG_ZMK_RGB_UNDERGLOW_BRT_START
#else
#define UNDERGLOW_HUE 0
#define UNDERGLOW_SAT 100
#define UNDERGLOW_BRT 100
#endif

/* The underglow is capped at this brightness to keep its current draw down;
 * five status LEDs at full white would draw more than the strip they follow. */
#ifdef CONFIG_ZMK_RGB_UNDERGLOW_BRT_MAX
#define UNDERGLOW_BRT_MAX CONFIG_ZMK_RGB_UNDERGLOW_BRT_MAX
#else
#define UNDERGLOW_BRT_MAX 100
#endif

/* Fifteen steps per second is smooth enough for a chase and cheap to run. */
#define FRAME_INTERVAL_MS 66

/* Garland: the lit LED steps on every tick, and the chase wraps every lap. */
#define GARLAND_STEP_MS 250
#define GARLAND_LAP 12
#define GARLAND_GLOW 4

/* The idle colour follows the underglow's hue and saturation, but not its
 * brightness below this floor: BRT_START is 10% (about 6 of 255), which is
 * invisible on five LEDs. */
#define IDLE_BRT_MIN 35

#define FLASH_MS 600
#define BATTERY_FLASH_MS 1500

/* A battery below 20% blinks one red LED once a minute: 300 ms off/on/off is
 * long enough to catch the eye and short enough not to be a nuisance. */
#define LOW_BATTERY_BLINK_PERIOD_MS 60000
#define LOW_BATTERY_BLINK_MS 1400

static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);

/* What the LEDs are showing besides the underglow colour, most recent first. */
enum status_mode {
    STATUS_IDLE,
    STATUS_LAYER,
    STATUS_BATTERY,
    STATUS_PROFILE,
    STATUS_GARLAND,
};

static struct {
    enum status_mode mode;
    int64_t mode_until;
    uint8_t profile;
    uint8_t battery;
    bool battery_seen;
    uint8_t layer;
    bool garland;
    uint32_t garland_frame;
    uint32_t garland_position;
    int64_t garland_last;
} state = {
    .mode = STATUS_IDLE,
    .profile = 0,
    .battery = 0,
};

static struct led_rgb pixels[STRIP_LEN];

static void schedule_next_frame(void);

/* Percentages above 100 come from the underglow's own steps, and silently
 * wrapping them would dim the LEDs instead of holding the brightest value. */
static uint8_t scale(uint8_t value, uint8_t percent) {
    if (percent > 100) {
        percent = 100;
    }
    return (uint8_t)((uint16_t)value * percent / 100);
}

/* Hue in degrees, saturation and brightness in percent, as ZMK's underglow
 * configures them. */
static struct led_rgb hsb_to_rgb(struct zmk_led_hsb hsb) {
    uint8_t v = scale(0xFF, hsb.b);
    uint8_t s = scale(0xFF, hsb.s);
    /* Hue splits the circle into six sectors, each with its own ramp. */
    int32_t sector = (int32_t)hsb.h * 6 / 360;
    int32_t ramp = (int32_t)hsb.h * 6 % 360 * 255 / 360;
    uint8_t p = v - (uint16_t)v * s / 255;
    uint8_t lower = v - (uint16_t)v * s / 255 * ramp / 255;
    uint8_t upper = v - (uint16_t)v * s / 255 * (255 - ramp) / 255;

    switch (sector % 6) {
    case 0:
        return (struct led_rgb){.r = v, .g = upper, .b = p};
    case 1:
        return (struct led_rgb){.r = lower, .g = v, .b = p};
    case 2:
        return (struct led_rgb){.r = p, .g = v, .b = upper};
    case 3:
        return (struct led_rgb){.r = p, .g = lower, .b = v};
    case 4:
        return (struct led_rgb){.r = upper, .g = p, .b = v};
    default:
        return (struct led_rgb){.r = v, .g = p, .b = lower};
    }
}

static void fill(struct led_rgb colour) {
    for (size_t i = 0; i < STRIP_LEN; i++) {
        pixels[i] = colour;
    }
}

static void show(void) {
    if (!device_is_ready(strip)) {
        return;
    }

    int err = led_strip_update_rgb(strip, pixels, STRIP_LEN);
    if (err < 0) {
        LOG_ERR("Failed to update the status LEDs (%d)", err);
    }
}

/* The underglow colour, which is also what the LEDs idle at. The underglow
 * exposes no colour getter, but calc_hue(0) returns its stored colour
 * unchanged, so asking it for a zero-step gives the live colour. */
static struct led_rgb underglow_colour(void) {
    /* The colour is mirrored whether or not the underglow is switched on. The
     * shield turns the underglow off on battery (AUTO_OFF_USB), and following
     * that here would leave the status LEDs dark exactly when the keyboard is
     * used wirelessly, which reads as "the LEDs do not work". */
    struct zmk_led_hsb hsb = zmk_rgb_underglow_calc_hue(0);
    if (hsb.h == 0 && hsb.s == 0 && hsb.b == 0) {
        /* No underglow to mirror: fall back to the configured start colour. */
        hsb = (struct zmk_led_hsb){
            .h = UNDERGLOW_HUE,
            .s = UNDERGLOW_SAT,
            .b = UNDERGLOW_BRT,
        };
    }

    /* The underglow is capped to keep its current draw down, and the status
     * LEDs follow it there: five at full white would draw more than the
     * thirty-six they mirror. */
    if (hsb.b > UNDERGLOW_BRT_MAX) {
        hsb.b = UNDERGLOW_BRT_MAX;
    }

    /* The underglow often runs very dim (BRT_START is 10, about 6 of 255).
     * Mirroring that literally makes five status LEDs look dead, so the hue
     * and saturation are followed but a dim setting is lifted to a visible
     * floor. An explicit zero stays dark: that is the user asking for off. */
    if (hsb.b > 0 && hsb.b < IDLE_BRT_MIN) {
        hsb.b = IDLE_BRT_MIN;
    }

    return hsb_to_rgb(hsb);
}

/* A colour per Bluetooth profile, so the profile is recognisable at a glance. */
static struct led_rgb profile_colour(uint8_t profile) {
    switch (profile) {
    case 0:
        return (struct led_rgb){.r = 0x40, .g = 0x00, .b = 0x00};
    case 1:
        return (struct led_rgb){.r = 0x00, .g = 0x40, .b = 0x00};
    case 2:
        return (struct led_rgb){.r = 0x00, .g = 0x00, .b = 0x40};
    case 3:
        return (struct led_rgb){.r = 0x40, .g = 0x00, .b = 0x40};
    default:
        return (struct led_rgb){.r = 0x40, .g = 0x40, .b = 0x00};
    }
}

/* Battery level as a bar: one LED per 20%, red when it is getting low. Even
 * an empty battery keeps one red LED lit, since a dark strip looks like no
 * status at all. */
/* How many of the five LEDs the battery level fills: five at 80-100%, four at
 * 60-80%, three at 40-60%, two at 20-40%, and one below that. */
static uint8_t battery_leds_lit(uint8_t percent) {
    if (percent >= 80) {
        return 5;
    }
    if (percent >= 60) {
        return 4;
    }
    if (percent >= 40) {
        return 3;
    }
    if (percent >= 20) {
        return 2;
    }
    return 1;
}

static void render_battery(void) {
    uint8_t lit = battery_leds_lit(state.battery);

    const struct led_rgb green = {.r = 0x00, .g = 0x40, .b = 0x00};
    const struct led_rgb orange = {.r = 0x40, .g = scale(0x40, 50), .b = 0x00};
    const struct led_rgb red = {.r = 0x40, .g = 0x00, .b = 0x00};

    /* Green from 60% up, orange in the middle, red at the bottom. */
    struct led_rgb colour;
    if (state.battery < 20) {
        colour = red;
    } else if (state.battery < 60) {
        colour = orange;
    } else {
        colour = green;
    }

    fill((struct led_rgb){0});
    for (size_t i = 0; i < lit && i < STRIP_LEN; i++) {
        pixels[i] = colour;
    }
}

/* The active layer is shown as a count of lit LEDs: amber below the top
 * layer, cyan for it. */
static void render_layer(void) {
    struct led_rgb colour = {.r = 0x40, .g = scale(0x40, 60), .b = 0x00};
    size_t lit = state.layer + 1;

    if (state.layer >= 5) {
        colour = (struct led_rgb){.r = 0x00, .g = 0x40, .b = 0x40};
    }

    fill((struct led_rgb){0});
    for (size_t i = 0; i < lit && i < STRIP_LEN; i++) {
        pixels[i] = colour;
    }
}

/* A warm white that travels around the group, two up and three down. */
static void render_garland(int64_t now) {
    if (now - state.garland_last >= GARLAND_STEP_MS) {
        state.garland_last = now;
        state.garland_frame++;
        /* The wave position is its own counter rather than a modulus of
         * garland_frame: the frame counter is a uint32_t that wraps, and
         * deriving the position from it makes the animation freeze for a step
         * at the wrap (0xffffffff and 0 are both 0 mod 5). */
        state.garland_position = (state.garland_position + 1) % STRIP_LEN;
    }

    for (size_t i = 0; i < STRIP_LEN; i++) {
        /* A warm light travels along the strip. The wave advances one LED per
         * step, so consecutive LEDs light in turn and the glow clearly walks
         * up and down the strip. */
        uint32_t position = state.garland_position;
        uint32_t distance = (position + STRIP_LEN - i) % STRIP_LEN;
        uint8_t level = distance < GARLAND_GLOW ? (uint8_t)(0x40 - distance * 0x10) : 0x00;
        pixels[i] = (struct led_rgb){.r = level, .g = scale(level, 70), .b = scale(level, 30)};
    }
}

static void render(int64_t now) {
    /* Below 20% one red LED blinks once a minute, but only while idling: a
     * profile or battery flash is information the user just asked for and
     * must not be hidden behind it. */
    /* Below 20% one red LED blinks once a minute, both while idling and while
     * the garland is playing: a garland must not hide a battery that is about
     * to die. Profile, layer and battery displays are information the user
     * just asked for, so the blink stays out of those. */
    if ((state.mode == STATUS_IDLE || state.mode == STATUS_GARLAND) && state.battery_seen &&
        state.battery < 20) {
        int64_t into_minute = now % LOW_BATTERY_BLINK_PERIOD_MS;
        bool in_blink = into_minute < LOW_BATTERY_BLINK_MS;
        bool blink_on = (into_minute / (LOW_BATTERY_BLINK_MS / 2)) % 2 == 0;
        if (in_blink) {
            fill((struct led_rgb){0});
            if (blink_on) {
                pixels[0] = (struct led_rgb){.r = 0x40, .g = 0x00, .b = 0x00};
            }
            return;
        }
    }

    switch (state.mode) {
    case STATUS_GARLAND:
        render_garland(now);
        break;
    case STATUS_BATTERY:
        render_battery();
        break;
    case STATUS_LAYER:
        render_layer();
        break;
    case STATUS_PROFILE: {
        bool on = (now / (FLASH_MS / 2)) % 2 == 0;
        fill(on ? profile_colour(state.profile) : (struct led_rgb){0});
        break;
    }
    case STATUS_IDLE:
    default:
        fill(underglow_colour());
        break;
    }
}

static void start_mode(enum status_mode mode, int64_t duration_ms) {
    state.mode = mode;
    state.mode_until = k_uptime_get() + duration_ms;
}

static void expire_mode(int64_t now) {
    if (state.mode == STATUS_IDLE || state.mode == STATUS_GARLAND) {
        return;
    }
    if (now >= state.mode_until) {
        /* A status flash interrupts the garland, but must not switch it off. */
        state.mode = state.garland ? STATUS_GARLAND : STATUS_IDLE;
    }
}

static int status_led_listener(const zmk_event_t *eh) {
    const struct zmk_ble_active_profile_changed *profile =
        as_zmk_ble_active_profile_changed(eh);
    if (profile != NULL) {
        state.profile = profile->index;
        start_mode(STATUS_PROFILE, FLASH_MS * 3);
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_battery_state_changed *battery = as_zmk_battery_state_changed(eh);
    if (battery != NULL) {
        /* Report when the level changes, not on every periodic sample. A first
         * report always counts, even at 0%, which is the level that matters. */
        if (!state.battery_seen || battery->state_of_charge != state.battery) {
            state.battery = battery->state_of_charge;
            state.battery_seen = true;
            start_mode(STATUS_BATTERY, BATTERY_FLASH_MS);
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_layer_state_changed *layer = as_zmk_layer_state_changed(eh);
    if (layer != NULL && layer->state && layer->layer != state.layer) {
        state.layer = layer->layer;
        start_mode(STATUS_LAYER, FLASH_MS);
        return ZMK_EV_EVENT_BUBBLE;
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(status_leds, status_led_listener);
ZMK_SUBSCRIPTION(status_leds, zmk_ble_active_profile_changed);
ZMK_SUBSCRIPTION(status_leds, zmk_battery_state_changed);
ZMK_SUBSCRIPTION(status_leds, zmk_layer_state_changed);

static void status_led_frame(struct k_work *work) {
    int64_t now = k_uptime_get();

    expire_mode(now);
    render(now);
    show();
    schedule_next_frame();
}

static K_WORK_DELAYABLE_DEFINE(frame_work, status_led_frame);

/*
 * Frames are drawn on ZMK's low-priority work queue, the one ZMK's own
 * underglow and indicator LEDs use. A frame writes to the strip over SPI and
 * blocks until the transfer completes; on the system work queue that write
 * would sit in front of key event processing and make typing stutter.
 */
static void schedule_next_frame(void) {
    k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &frame_work,
                                K_MSEC(FRAME_INTERVAL_MS));
}

/*
 * The frame work re-arms itself, so there is only ever one frame in flight and
 * no locking is needed between these calls and the frame handler.
 */
int zmk_status_leds_toggle_garland(void) {
    k_work_cancel_delayable(&frame_work);
    state.garland = !state.garland;
    state.mode = state.garland ? STATUS_GARLAND : STATUS_IDLE;
    state.garland_last = 0;
    state.garland_position = 0;
    schedule_next_frame();
    return 0;
}

bool zmk_status_leds_garland_active(void) {
    return state.garland;
}

int zmk_status_leds_show_battery(void) {
    k_work_cancel_delayable(&frame_work);
    state.battery = zmk_battery_state_of_charge();
    state.battery_seen = true;
    start_mode(STATUS_BATTERY, BATTERY_FLASH_MS);
    schedule_next_frame();
    return 0;
}

static int status_leds_init(void) {
    /* The strip driver and this driver both initialise at APPLICATION
     * priority, so their order is decided by the link, not by the code. A
     * not-ready strip here used to abort the driver for the whole session,
     * with no frames and no visible error (CONFIG_LOG is off in this build),
     * which looks exactly like a dead LED group. The frame handler waits for
     * the device instead, so a late strip only costs the first frames. */
    if (!device_is_ready(strip)) {
        LOG_WRN("Status LED strip is not ready yet, deferring the first frame");
    }

    state.battery = zmk_battery_state_of_charge();
    state.profile = zmk_ble_active_profile_index();
    schedule_next_frame();
    return 0;
}

SYS_INIT(status_leds_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
