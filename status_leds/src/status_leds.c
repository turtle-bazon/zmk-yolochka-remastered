/*
 * Copyright (c) 2024 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

/*
 * The status LED group is five extra WS2812 LEDs on their own data line, two
 * above the keys and three below. They stay dark when nothing is happening and
 * flash to report the active Bluetooth profile and the battery level, then go
 * dark again. The held layers are different: each one lights its own pair of
 * LEDs for as long as it is held, so letting go of a momentary layer and
 * pressing it again shows the same thing both times. The garland mode steps a
 * palette of solid colours along the group, for a Christmas tree look.
 */

#include <zephyr/device.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/keymap.h>
#include <zmk/rgb_underglow.h>
#include <zmk/status_leds.h>
#include <zmk/workqueue.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define STRIP_NODE DT_NODELABEL(status_led_strip)

#if !DT_NODE_EXISTS(STRIP_NODE)
#error "The status LED group needs a status_led_strip node in devicetree"
#endif

#define STRIP_LEN DT_PROP(STRIP_NODE, chain_length)

/* Fifteen steps per second is smooth enough for a chase and cheap to run. */
#define FRAME_INTERVAL_MS 66

/* Garland: a palette of solid colours, one per LED, shifting along the group
 * every half second. Each LED shows one palette colour at a flat level, so
 * the strip steps between colours rather than blending them. The colours,
 * their brightness and the step all come from Kconfig, because the case
 * colour decides which hues survive and every case is different. */
#define GARLAND_STEP_MS CONFIG_ZMK_STATUS_LEDS_GARLAND_STEP_MS
/* How many colours the garland can hold. The palette arrives as a config
 * string, so this is a bound on the array, not the number in use. */
#define GARLAND_MAX_COLOURS 16
#define GARLAND_COLOURS GARLAND_MAX_COLOURS
/* Fully lit palette colours are too bright for five LEDs beside the keys, so
 * the garland runs at a fixed fraction of each colour. */
#define GARLAND_BRT CONFIG_ZMK_STATUS_LEDS_GARLAND_BRIGHTNESS

/* The host tests compile this driver without Kconfig, and a board that does
 * not set the values gets the same palette the turquoise case was tuned for:
 * red, mint, blue, cyan, green. */
#ifndef CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS
#define CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS "FF0000,00FF80,0000FF,00FFFF,00FF00"
#endif
#ifndef CONFIG_ZMK_STATUS_LEDS_GARLAND_BRIGHTNESS
#define CONFIG_ZMK_STATUS_LEDS_GARLAND_BRIGHTNESS 45
#endif
#ifndef CONFIG_ZMK_STATUS_LEDS_GARLAND_STEP_MS
#define CONFIG_ZMK_STATUS_LEDS_GARLAND_STEP_MS 500
#endif

#define FLASH_MS 600
#define BATTERY_FLASH_MS 1500

/* The battery is a slow indicator, so a report is only worth showing once the
 * level has moved a whole step; otherwise every periodic report would flash. */
#define BATTERY_STEP_PERCENT 5

/* Below 20% one red LED blinks once every ten minutes: rare enough to ignore,
 * timed so it is not missed. Below 10% it blinks twice a minute instead,
 * because that is the level at which the keyboard is about to die. */
#define LOW_BATTERY_PERCENT 20
#define LOW_BATTERY_BLINK_PERIOD_MS 600000
#define LOW_BATTERY_BLINK_MS 1400
#define CRITICAL_BATTERY_PERCENT 10
#define CRITICAL_BATTERY_BLINK_PERIOD_MS 60000
#define CRITICAL_BATTERY_BLINK_MS 600
#define CRITICAL_BATTERY_BLINK_GAP_MS 400

/* Holding the layer the LEDs are configured on turns the group into a glow
 * that walks smoothly round the colour wheel, so the layer is obvious even
 * before any key does something. */
#define CONTROL_LAYER 5
/* 72 degrees a second: one hue cycle every 5 s. Slow enough to read as a smooth
 * glow, fast enough that a tap on the control layer shows the colour moving. */
#define GLOW_DEG_PER_SEC 72
#define GLOW_SAT 100
#define GLOW_BRT 45
/* The glow blinks on top of the sweep: a quarter second lit, a quarter second
 * dark, one pulse every half second. Two pulses a second cannot be mistaken
 * for the garland's half-second palette shift, and the darkness makes the
 * group obvious even when the hue happens to match the case colour. */
#define GLOW_BLINK_PERIOD_MS 500
#define GLOW_BLINK_ON_MS 250

/* Toggling the garland from the control layer shows what was chosen for a
 * moment before the glow comes back, so the key has visible feedback even
 * though the glow outranks the garland while the layer is held. */
#define CONFIRM_MS 1500

static const struct device *const strip = DEVICE_DT_GET(STRIP_NODE);

/* What the LEDs are showing besides the underglow colour, most recent first.
 * The glow outranks everything else: while the control layer is held it is
 * what the group shows, apart from a short confirmation after a garland
 * toggle and the flashes that report a status change. */
enum status_mode {
    STATUS_IDLE,
    STATUS_LAYER,
    STATUS_BATTERY,
    STATUS_PROFILE,
    STATUS_PROFILE_CLEAR,
    STATUS_CLEAR_ALL,
    STATUS_GARLAND,
    STATUS_GLOW,
};

/* Profile reports are counted in 0.1 s pulses: the eye counts the pulses
 * rather than timing a window. Selecting a profile and clearing the current
 * one both blink twice, and clearing every profile blinks four times so the
 * two cannot be mistaken for each other. */
#define PROFILE_SELECT_BLINKS 2
#define PROFILE_CLEAR_BLINKS 2
#define CLEAR_ALL_BLINKS 4
#define PROFILE_BLINK_MS 100
#define PROFILE_DURATION_MS (2 * PROFILE_BLINK_MS * PROFILE_SELECT_BLINKS)
#define CLEAR_DURATION_MS (2 * PROFILE_BLINK_MS * PROFILE_CLEAR_BLINKS)
#define CLEAR_ALL_DURATION_MS (2 * PROFILE_BLINK_MS * CLEAR_ALL_BLINKS)

static struct {
    enum status_mode mode;
    int64_t mode_until;
    uint8_t profile;
    uint8_t battery;
    bool battery_seen;
    bool garland;
    uint32_t garland_position;
    int64_t garland_last;
    bool glow_started;
    int64_t glow_start;
    enum status_mode confirm_mode;
    int64_t confirm_until;
    int64_t blink_start;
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

/* Every Bluetooth profile display is blue, so a profile is told apart by which
 * LEDs are lit rather than by their colour. The positions are the same for the
 * clear blink, which has to say which profile was cleared. */
#define PROFILE_BLUE                                                                              \
    (struct led_rgb) { .r = 0x00, .g = 0x00, .b = 0x40 }

/* One entry per profile, as a mask over the five LEDs; profile 0 is the first
 * one. Beyond the three this keyboard uses, each profile lights one more. */
static const uint8_t profile_led_mask[] = {
    0x01, /* profile 1: LED 1 */
    0x0c, /* profile 2: LEDs 3 and 4 */
    0x13, /* profile 3: LEDs 1, 2 and 5 */
    0x1e, /* profile 4: LEDs 2, 3, 4 and 5 */
    0x1f, /* profile 5: all five */
};

#define PROFILE_DISPLAYS (sizeof(profile_led_mask) / sizeof(profile_led_mask[0]))

/* Which LEDs report a profile. An index past the table is past anything the
 * firmware can select, but it arrives from an event, so it must still say
 * something: the last entry is the one every extra profile shares. */
static uint8_t profile_leds(uint8_t profile) {
    if (profile >= PROFILE_DISPLAYS) {
        return profile_led_mask[PROFILE_DISPLAYS - 1];
    }
    return profile_led_mask[profile];
}

/* The blink that reports a profile: 0.1 s on, 0.1 s off, counted from the
 * press so the first pulse is lit and the eye can count from the start. */
static bool profile_blink_on(int64_t now, int64_t blinks) {
    int64_t period = 2 * PROFILE_BLINK_MS;
    return (now % period) < PROFILE_BLINK_MS && (now / period) < blinks;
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

/* The highest layer held right now, or 0 for none. Layers above the control
 * one are ignored: they are not part of this keymap's held set. */
static uint8_t held_layer(void) {
    for (uint8_t layer = 4; layer >= 1; layer--) {
        if (zmk_keymap_layer_active(layer)) {
            return layer;
        }
    }
    return 0;
}

/* Each held layer lights its own set of status LEDs, two above the keys and
 * three below: layer 1 the second and fifth, layer 2 the third, layer 3 the
 * fourth, layer 4 the third and fourth. Layer 2's and layer 3's LEDs both lie
 * inside layer 4's pair, so the higher layer's pattern covers them.
 *
 * Only the highest held layer is drawn. A layer key does not release the ones
 * already down, so pressing layer 4 while layer 1 is still held leaves both
 * active; the lower layer's LEDs have to go out, not stay on beside the higher
 * one's, or the strip shows a pattern no layer actually owns.
 *
 * Layer 5 is the control layer, which hands the group to the glow instead, so
 * it has no entry: 0 means the default layer, which is never drawn. */
static const uint8_t layer_led_mask[] = {
    [1] = (1 << 1) | (1 << 4),
    [2] = 1 << 2,
    [3] = 1 << 3,
    [4] = (1 << 2) | (1 << 3),
};

/* One colour for every held layer: the position of the lit LEDs is the signal,
 * and a second colour would only compete with the amber the board already
 * shows dim green through its case. */
static struct led_rgb layer_colour(void) {
    return (struct led_rgb){.r = 0x40, .g = scale(0x40, 60), .b = 0x00};
}

static void render_layer(void) {
    fill((struct led_rgb){0});

    uint8_t layer = held_layer();
    if (layer == 0 || layer >= sizeof(layer_led_mask)) {
        return;
    }

    struct led_rgb colour = layer_colour();
    for (size_t led = 0; led < STRIP_LEN; led++) {
        if (layer_led_mask[layer] & (1 << led)) {
            pixels[led] = colour;
        }
    }
}

/* The garland palette: solid colours, one per LED, stepped along the group.
 * Five entries for the five LEDs, so the strip shows five distinct colours at
 * once and shifts them together rather than blending between them.
 *
 * The LEDs sit behind a turquoise case. It passes green and blue well and
 * attenuates red, so a mixed hue leans on whichever channel the case favours.
 * What the case does to each colour was reported from the board, not guessed:
 * orange (red + green) came out green, because green passes and red does not;
 * purple (red + blue) came out blue, for the same reason. Both of those are
 * red carrying a second channel, and only the second channel survives - so
 * neither can be told apart from its partner.
 *
 * That leaves red, green, blue and cyan: four colours the case can tell apart.
 * White was tried as a fifth and read as cyan on the board, because it is red +
 * green + blue and only the green and blue survive the case - the same collapse
 * as orange and purple.
 *
 * The fifth step is mint: green with half the blue. It is a real hue rather
 * than cyan repeated dimmer, and between them the case keeps green and blue,
 * so both channels survive. It sits between green and cyan by construction,
 * which is the cost of asking for a fifth colour out of a case that only lets
 * two channels through - the difference from cyan is a halved blue channel,
 * smaller than the three-to-one brightness step a dim cyan gave.
 *
 * The order below is not the order of brightness or hue: the strip shows the
 * table as a rotation, so entries next to each other in the table are next to
 * each other on the board, every step, for ever. Mint is the hardest colour to
 * tell apart here, from cyan above all and from green second, so it is put
 * between red and blue - the two colours it resembles least. That way no phase
 * ever puts mint beside cyan, and the step it changes from and to is red then
 * blue rather than a near-neighbour. */
static const struct led_rgb garland_default[] = {
    {.r = 0xFF, .g = 0x00, .b = 0x00}, /* red - dimmed by the case, still its own colour */
    {.r = 0x00, .g = 0xFF, .b = 0x80}, /* mint - green carrying half the blue of cyan */
    {.r = 0x00, .g = 0x00, .b = 0xFF}, /* blue */
    {.r = 0x00, .g = 0xFF, .b = 0xFF}, /* cyan - the case's own passband */
    {.r = 0x00, .g = 0xFF, .b = 0x00}, /* green */
};

/* The palette in use. It starts as the built-in default above and is replaced
 * by the colours in CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS when that parses.
 * Seeded rather than left empty: a frame must never divide by a zero count, and
 * the count must match the entries actually filled here, not the array bound. */
#define GARLAND_DEFAULT_COUNT 5
static struct led_rgb garland_palette[GARLAND_MAX_COLOURS] = {
    {.r = 0xFF, .g = 0x00, .b = 0x00},
    {.r = 0x00, .g = 0xFF, .b = 0x80},
    {.r = 0x00, .g = 0x00, .b = 0xFF},
    {.r = 0x00, .g = 0xFF, .b = 0xFF},
    {.r = 0x00, .g = 0xFF, .b = 0x00},
};
static size_t garland_count = GARLAND_DEFAULT_COUNT;

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* Reads one RRGGBB triplet at s and stores it in out. Returns the number of
 * characters consumed (6), or 0 when the text there is not a triplet. */
static size_t parse_rgb(const char *s, struct led_rgb *out) {
    int channels[3];
    for (int i = 0; i < 3; i++) {
        int high = hex_digit(s[i * 2]);
        int low = hex_digit(s[i * 2 + 1]);
        if (high < 0 || low < 0) {
            return 0;
        }
        channels[i] = high * 16 + low;
    }
    *out = (struct led_rgb){.r = channels[0], .g = channels[1], .b = channels[2]};
    return 6;
}

/* Splits a comma or space separated list of RRGGBB triplets into the palette.
 * A list that is empty or longer than the array is rejected whole, so a typo
 * in the config gives the default palette rather than a half-lit strip: the
 * strip is the only indicator on the board. */
static bool parse_palette(const char *text, size_t len) {
    struct led_rgb parsed[GARLAND_MAX_COLOURS];
    size_t used = 0;
    size_t i = 0;

    while (i < len) {
        char c = text[i];
        if (c == ',' || c == ' ' || c == '\t') {
            i++;
            continue;
        }
        if (used == GARLAND_MAX_COLOURS) {
            return false;
        }
        size_t taken = parse_rgb(text + i, &parsed[used]);
        if (taken == 0) {
            return false;
        }
        used++;
        i += taken;
    }
    if (used == 0) {
        return false;
    }
    memcpy(garland_palette, parsed, used * sizeof(parsed[0]));
    garland_count = used;
    return true;
}

static void load_palette(void) {
    memcpy(garland_palette, garland_default, sizeof(garland_default));
    garland_count = sizeof(garland_default) / sizeof(garland_default[0]);
    const char *configured = CONFIG_ZMK_STATUS_LEDS_GARLAND_COLOURS;
    if (!parse_palette(configured, strlen(configured))) {
        LOG_WRN("garland colours \"%s\" are not 1-%d RRGGBB values; using the default palette",
                configured, GARLAND_MAX_COLOURS);
    }
}

/* A palette colour at the garland's own brightness, so the group is festive
 * without being brighter than the keyboard it sits on. */
static struct led_rgb garland_colour(uint32_t index) {
    struct led_rgb colour = garland_palette[index % garland_count];
    colour.r = scale(colour.r, GARLAND_BRT);
    colour.g = scale(colour.g, GARLAND_BRT);
    colour.b = scale(colour.b, GARLAND_BRT);
    return colour;
}

/* The palette shifts along the group every GARLAND_STEP_MS: each LED jumps to
 * its neighbour's colour, so the colours travel without any fade between. */
static void render_garland(int64_t now) {
    if (now - state.garland_last >= GARLAND_STEP_MS) {
        state.garland_last = now;
        /* The shift is kept in its own counter, bounded by the palette size,
         * so it cannot overflow however long the keyboard runs. */
        state.garland_position = (state.garland_position + 1) % garland_count;
    }

    for (size_t i = 0; i < STRIP_LEN; i++) {
        pixels[i] = garland_colour(state.garland_position + i);
    }
}

static void render_glow(int64_t now) {
    /* One hue for the whole group, sweeping with time. Every LED showing the
     * same colour is what tells the glow apart from the garland, which puts a
     * different palette colour on each LED. Timing from glow_start keeps the
     * group where it was left instead of jumping back to red each visit. */
    int64_t elapsed = now - state.glow_start;
    if (elapsed < 0) {
        elapsed = 0;
    }

    /* The sweep blinks on a quarter-second on, quarter-second off rhythm. The
     * pattern is timed from glow_start too, so a blink never starts mid-dark:
     * pressing the layer always shows a lit frame for a quarter second. */
    if (elapsed % GLOW_BLINK_PERIOD_MS >= GLOW_BLINK_ON_MS) {
        fill((struct led_rgb){0});
        return;
    }

    struct zmk_led_hsb hsb = {
        .h = (uint32_t)((elapsed * GLOW_DEG_PER_SEC) / 1000) % 360,
        .s = GLOW_SAT,
        .b = GLOW_BRT,
    };
    fill(hsb_to_rgb(hsb));
}

/* The mode the group falls back to when nothing is being reported: a garland
 * toggle confirmation while it lasts, then the glow while the control layer is
 * held, then the LEDs of any held layer, otherwise the garland if it is on,
 * else dark. A held layer outranks the garland because it is a key the user is
 * pressing right now; the glow still outranks it, as the control layer is
 * where the garland is toggled from. */
static enum status_mode base_mode(void) {
    if (zmk_keymap_layer_active(CONTROL_LAYER)) {
        return STATUS_GLOW;
    }
    if (held_layer() != 0) {
        return STATUS_LAYER;
    }
    return state.garland ? STATUS_GARLAND : STATUS_IDLE;
}

static void render(int64_t now) {
    /* A dying battery is worth interrupting the glow or the garland for, but
     * not a status display the user just asked for. Below 20% one red LED
     * blinks; below 10% it blinks twice as an answer that this is urgent. */
    enum status_mode base = base_mode();
    if ((base == STATUS_GARLAND || base == STATUS_GLOW || base == STATUS_IDLE ||
         base == STATUS_LAYER) &&
        state.battery_seen && state.battery < LOW_BATTERY_PERCENT) {
        bool critical = state.battery < CRITICAL_BATTERY_PERCENT;
        int64_t period = critical ? CRITICAL_BATTERY_BLINK_PERIOD_MS : LOW_BATTERY_BLINK_PERIOD_MS;
        int64_t span = critical ? (2 * CRITICAL_BATTERY_BLINK_MS + CRITICAL_BATTERY_BLINK_GAP_MS)
                                : LOW_BATTERY_BLINK_MS;
        int64_t into = now % period;
        if (into < span) {
            fill((struct led_rgb){0});
            /* Below 10% the window holds two pulses separated by a dark gap,
             * so the eye reads "twice" rather than one longer blink. */
            bool on;
            if (critical) {
                int64_t pulse = CRITICAL_BATTERY_BLINK_MS;
                int64_t gap = CRITICAL_BATTERY_BLINK_GAP_MS;
                on = into < pulse || (into >= pulse + gap && into < 2 * pulse + gap);
            } else {
                on = true;
            }
            if (on) {
                pixels[0] = (struct led_rgb){.r = 0x40, .g = 0x00, .b = 0x00};
            }
            return;
        }
    }

    /* Turning the garland on or off from the control layer happens while the
     * layer glow is showing, so the change would otherwise be invisible. The
     * confirmation plays in place of the decoration for a moment, without
     * changing which mode the group is actually in. */
    bool base_showing = state.mode == STATUS_GARLAND || state.mode == STATUS_GLOW ||
                        state.mode == STATUS_IDLE || state.mode == STATUS_LAYER;
    if (base_showing && now < state.confirm_until && state.confirm_until - now <= CONFIRM_MS) {
        if (state.confirm_mode == STATUS_GARLAND) {
            render_garland(now);
        } else {
            fill((struct led_rgb){0});
        }
        return;
    }

    switch (state.mode) {
    case STATUS_GARLAND:
        render_garland(now);
        break;
    case STATUS_GLOW:
        render_glow(now);
        break;
    case STATUS_LAYER:
        render_layer();
        break;
    case STATUS_BATTERY:
        render_battery();
        break;
    case STATUS_PROFILE:
    case STATUS_PROFILE_CLEAR:
    case STATUS_CLEAR_ALL: {
        /* All blue, told apart by which LEDs. Selecting a profile blinks those
         * LEDs twice and clearing the current one twice, while BT_CLR_ALL
         * blinks all five four times, so the count says which happened. */
        bool lit;
        uint8_t leds = state.mode == STATUS_CLEAR_ALL ? (uint8_t)0x1F : profile_leds(state.profile);
        if (state.mode == STATUS_PROFILE) {
            lit = profile_blink_on(now - state.blink_start, PROFILE_SELECT_BLINKS);
        } else if (state.mode == STATUS_PROFILE_CLEAR) {
            lit = profile_blink_on(now - state.blink_start, PROFILE_CLEAR_BLINKS);
        } else {
            lit = profile_blink_on(now - state.blink_start, CLEAR_ALL_BLINKS);
        }
        fill((struct led_rgb){0});
        if (lit) {
            for (size_t i = 0; i < STRIP_LEN; i++) {
                if (leds & (1u << i)) {
                    pixels[i] = PROFILE_BLUE;
                }
            }
        }
        break;
    }
    case STATUS_IDLE:
    default:
        fill((struct led_rgb){0});
        break;
    }
}

static void start_mode(enum status_mode mode, int64_t duration_ms) {
    state.mode = mode;
    state.mode_until = k_uptime_get() + duration_ms;
    state.blink_start = k_uptime_get();
}

static void expire_mode(int64_t now) {
    if (state.mode == STATUS_IDLE || state.mode == STATUS_GARLAND || state.mode == STATUS_GLOW ||
        state.mode == STATUS_LAYER) {
        return;
    }
    if (now < state.mode_until) {
        return;
    }
    /* A status flash interrupts the glow, the garland or a held layer's LEDs,
     * but must not switch any of them off, so the group returns to whatever it
     * was on. */
    state.mode = base_mode();
}

static int status_led_listener(const zmk_event_t *eh) {
    const struct zmk_ble_active_profile_changed *profile =
        as_zmk_ble_active_profile_changed(eh);
    if (profile != NULL) {
        state.profile = profile->index;
        start_mode(STATUS_PROFILE, PROFILE_DURATION_MS);
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_battery_state_changed *battery = as_zmk_battery_state_changed(eh);
    if (battery != NULL) {
        /* Report when the level crosses a 5% step, not on every periodic
         * sample: ZMK reports about once a minute, which would be a flash a
         * minute for a level that has not moved. A first report always counts,
         * even at 0%, because that is the level that matters. */
        if (!state.battery_seen || battery->state_of_charge / BATTERY_STEP_PERCENT !=
                                      state.battery / BATTERY_STEP_PERCENT) {
            state.battery = battery->state_of_charge;
            state.battery_seen = true;
            start_mode(STATUS_BATTERY, BATTERY_FLASH_MS);
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_layer_state_changed *layer = as_zmk_layer_state_changed(eh);
    if (layer != NULL) {
        /* The hold layers are drawn for as long as they are held, so the event
         * only says when to redraw. The control layer is held too, but starts
         * the glow, which is timed from the press. */
        if (layer->layer == CONTROL_LAYER && layer->state) {
            state.glow_start = k_uptime_get();
        }
        bool base_showing = state.mode == STATUS_GLOW || state.mode == STATUS_IDLE ||
                            state.mode == STATUS_GARLAND || state.mode == STATUS_LAYER;
        if (base_showing) {
            state.mode = base_mode();
            schedule_next_frame();
        }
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
#define GARLAND_SETTINGS_SUBTREE "status_leds"
#define GARLAND_SETTINGS_KEY GARLAND_SETTINGS_SUBTREE "/state"

static void save_garland(void) {
    uint8_t value = state.garland ? 1 : 0;
    settings_save_one(GARLAND_SETTINGS_KEY, &value, sizeof(value));
}

/* Restores the saved garland choice. ZMK's main() calls settings_load() at boot,
 * which delivers the stored value here; the strip then keeps the garland the
 * user last chose instead of starting dark on every power cycle. */
static int garland_setting_set(const char *name, size_t len, settings_read_cb read_cb,
                               void *cb_arg) {
    const char *next;
    if (!settings_name_steq(name, "state", &next) || next) {
        return -ENOENT;
    }
    if (len != sizeof(uint8_t)) {
        return -EINVAL;
    }

    uint8_t saved = 0;
    if (read_cb(cb_arg, &saved, sizeof(saved)) < 0) {
        return -EIO;
    }

    state.garland = saved != 0;
    state.garland_last = 0;
    state.garland_position = 0;
    /* A restored garland has to start drawing without waiting for a key press. */
    k_work_reschedule(&frame_work, K_NO_WAIT);
    LOG_INF("garland restored %s", state.garland ? "on" : "off");
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(status_leds, GARLAND_SETTINGS_SUBTREE, NULL, garland_setting_set,
                               NULL, NULL);

int zmk_status_leds_toggle_garland(void) {
    k_work_cancel_delayable(&frame_work);
    state.garland = !state.garland;
    state.garland_last = 0;
    state.garland_position = 0;
    /* The garland key sits on the control layer, so the toggle happens with that
     * layer held and the glow showing. Showing what was chosen for a moment is
     * the only way to see it: the animation itself for on, an empty strip for
     * off, then back to the glow. render() overlays the confirmation on whatever
     * the base mode is. Outside that layer there is no glow to interrupt, so no
     * confirmation is armed. */
    if (zmk_keymap_layer_active(CONTROL_LAYER)) {
        state.confirm_mode = state.garland ? STATUS_GARLAND : STATUS_IDLE;
        state.confirm_until = k_uptime_get() + CONFIRM_MS;
    } else {
        state.confirm_until = 0;
    }
    /* While the control layer is held the group is showing the glow, so the
     * toggle must not change that: the confirmation is a render overlay and the
     * garland only takes over once the layer is released. A held hold-layer
     * keeps its own LEDs, so the mode is whatever the base says now. */
    state.mode = base_mode();
    save_garland();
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

int zmk_status_leds_show_profile(void) {
    k_work_cancel_delayable(&frame_work);
    /* Read the profile now rather than trusting the copy kept from the last
     * profile event: if that event was missed, the key would show a stale
     * profile. The battery key reads its level the same way. */
    state.profile = zmk_ble_active_profile_index();
    start_mode(STATUS_PROFILE, PROFILE_DURATION_MS);
    schedule_next_frame();
    return 0;
}

int zmk_status_leds_clear_profile(void) {
    k_work_cancel_delayable(&frame_work);
    /* Read the profile before clearing: the index is what says which LEDs
     * blink, and it may change as a result of the clear. */
    state.profile = zmk_ble_active_profile_index();
    zmk_ble_clear_bonds();
    start_mode(STATUS_PROFILE_CLEAR, CLEAR_DURATION_MS);
    schedule_next_frame();
    return 0;
}

int zmk_status_leds_clear_all_profiles(void) {
    k_work_cancel_delayable(&frame_work);
    zmk_ble_clear_all_bonds();
    start_mode(STATUS_CLEAR_ALL, CLEAR_ALL_DURATION_MS);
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
    load_palette();
    schedule_next_frame();
    return 0;
}

SYS_INIT(status_leds_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
