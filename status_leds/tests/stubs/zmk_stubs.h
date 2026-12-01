/*
 * Stubs that let the real status_leds.c be compiled and its rendering logic
 * run on a host machine, where Zephyr and ZMK are not available.
 *
 * Only what status_leds.c touches is declared. Everything that needs hardware
 * is recorded here so a test can inspect what the driver asked for.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* --- configuration the build would normally provide --------------------- */

#ifndef CONFIG_ZMK_STATUS_LEDS
#define CONFIG_ZMK_STATUS_LEDS 1
#endif

#ifndef CONFIG_ZMK_RGB_UNDERGLOW_HUE_START
#define CONFIG_ZMK_RGB_UNDERGLOW_HUE_START 0
#endif

#ifndef CONFIG_ZMK_RGB_UNDERGLOW_SAT_START
#define CONFIG_ZMK_RGB_UNDERGLOW_SAT_START 100
#endif

#ifndef CONFIG_ZMK_RGB_UNDERGLOW_BRT_START
#define CONFIG_ZMK_RGB_UNDERGLOW_BRT_START 100
#endif

#ifndef CONFIG_APPLICATION_INIT_PRIORITY
#define CONFIG_APPLICATION_INIT_PRIORITY 90
#endif

#ifndef CONFIG_ZMK_LOG_LEVEL
#define CONFIG_ZMK_LOG_LEVEL 0
#endif

/* The garland behaviour is compiled on the host too: a devicetree macro that
 * the host build has no devicetree for, so it is taken as present. */
#ifndef DT_HAS_COMPAT_STATUS_OKAY
#define DT_HAS_COMPAT_STATUS_OKAY(compat) 1
#endif

#ifndef DT_INST_FOREACH_STATUS_OKAY
#define DT_INST_FOREACH_STATUS_OKAY(fn) fn(0)
#endif

/* --- devicetree --------------------------------------------------------- */

#define STRIP_LENGTH 5

#define DT_NODELABEL(name) 0
#define DT_NODE_EXISTS(node) 1
#define DT_PROP(node, prop) STRIP_LENGTH
#define DEVICE_DT_GET(node) ((struct device *)&stub_strip_device)

/* --- what the driver did, recorded for the test ------------------------- */

struct led_rgb {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

struct device {
    int unused;
};

extern struct device stub_strip_device;

/* The most recent frame the driver sent to the strip. */
extern struct led_rgb stub_last_frame[STRIP_LENGTH];
extern int stub_update_calls;
extern bool stub_strip_ready;

int led_strip_update_rgb(const struct device *dev, struct led_rgb *pixels, size_t num_pixels);
int device_is_ready(const struct device *dev);

/* --- kernel ------------------------------------------------------------- */

typedef int64_t k_timeout_t;
typedef int64_t k_uptime_t;

#define K_MSEC(ms) ((k_timeout_t)(ms))
#define K_NO_WAIT ((k_timeout_t)0)

struct k_work {
    int unused;
};

/* The driver arms a delayable work item every frame. The test drives the
 * frames by hand, so arming only records that it happened. */
extern int stub_schedule_calls;
extern int64_t stub_last_delay_ms;

void stub_work_reschedule(struct k_work *work, k_timeout_t delay);
void stub_work_cancel(struct k_work *work);

#define k_work_reschedule(work, delay) stub_work_reschedule((struct k_work *)(work), (delay))
#define k_work_cancel_delayable(work) stub_work_cancel((struct k_work *)(work))

/* Frames are drawn on ZMK's low-priority work queue. The test drives frames by
 * hand, so the queue is only recorded: a frame must be aimed at it, never at
 * the system queue, because the strip write blocks until the transfer ends. */
extern int stub_lowprio_schedule_calls;

struct k_work_q {
    int unused;
};

struct k_work_q *zmk_workqueue_lowprio_work_q(void);

void stub_work_reschedule_for_queue(struct k_work_q *queue, struct k_work *work,
                                    k_timeout_t delay);

#define k_work_reschedule_for_queue(queue, work, delay)                                          \
    stub_work_reschedule_for_queue((struct k_work_q *)(queue), (struct k_work *)(work), (delay))

/* The driver defines its handler itself and only needs the work item here. */
#define K_WORK_DELAYABLE_DEFINE(name, handler) struct k_work name

/* --- errors ------------------------------------------------------------- */

#ifndef ENODEV
#define ENODEV 19
#endif

int64_t k_uptime_get(void);

/* --- logging ------------------------------------------------------------ */

#define LOG_MODULE_DECLARE(...)
#define LOG_ERR(...)
#define LOG_WRN(...)
#define LOG_INF(...)

/* --- events ------------------------------------------------------------- */

typedef struct {
    const void *event;
} zmk_event_t;

#define ZMK_EV_EVENT_BUBBLE 0

#define ZMK_LISTENER(name, fn) static int (*name##_listener_fn)(const zmk_event_t *) = fn
#define ZMK_SUBSCRIPTION(name, event) static const int name##_sub_##event = 0

#define SYS_INIT(fn, level, prio) static const int stub_sys_init_##fn = 0

struct zmk_battery_state_changed {
    uint8_t state_of_charge;
};

struct zmk_ble_active_profile_changed {
    uint8_t index;
};

struct zmk_layer_state_changed {
    uint8_t layer;
    bool state;
    bool locked;
    int64_t timestamp;
};

const struct zmk_battery_state_changed *as_zmk_battery_state_changed(const zmk_event_t *eh);
const struct zmk_ble_active_profile_changed *as_zmk_ble_active_profile_changed(const zmk_event_t *eh);
const struct zmk_layer_state_changed *as_zmk_layer_state_changed(const zmk_event_t *eh);

/* Which layers the fake keymap says are held. Tests set a bit per layer; the
 * driver only reads them through zmk_keymap_layer_active(), as it does on
 * hardware, where several layers are active at once while a hold key is down. */
extern uint32_t stub_layer_mask;

static inline bool zmk_keymap_layer_active(uint8_t layer) {
    return layer < 32 && (stub_layer_mask & (1u << layer)) != 0;
}

/* --- Bluetooth bond clearing -------------------------------------------- */

/* bt_clear and bt_clear_all go through these. Counted so a test can tell that
 * the key did ask ZMK to clear, not merely show a blink. */
extern int stub_clear_bonds_calls;
extern int stub_clear_all_bonds_calls;

void zmk_ble_clear_bonds(void);
void zmk_ble_clear_all_bonds(void);

/* --- ZMK APIs ----------------------------------------------------------- */

struct zmk_led_hsb {
    uint16_t h;
    uint8_t s;
    uint8_t b;
};

extern bool stub_underglow_on;
extern struct zmk_led_hsb stub_underglow_colour;

int zmk_rgb_underglow_get_state(bool *state);
struct zmk_led_hsb zmk_rgb_underglow_calc_hue(int direction);
uint8_t zmk_battery_state_of_charge(void);
int zmk_ble_active_profile_index(void);
