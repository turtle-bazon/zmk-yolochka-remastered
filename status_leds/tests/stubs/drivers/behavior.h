#pragma once

/* Minimal stand-in for ZMK's behaviour driver API, enough to compile and
 * exercise the garland behaviour on the host. */

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zmk/behavior.h>

struct behavior_driver_api {
    int (*binding_pressed)(struct zmk_behavior_binding *binding,
                           struct zmk_behavior_binding_event event);
    int (*binding_released)(struct zmk_behavior_binding *binding,
                            struct zmk_behavior_binding_event event);
};

/* The real macro expands to DEVICE_DT_INST_DEFINE(inst, init_fn, ...). The
 * behaviour file passes NULL for the init function, so the host build only
 * needs to accept the argument list. */
#define BEHAVIOR_DT_INST_DEFINE(inst, init_fn, ...)                                                \
    static const void *const _behavior_stub_##inst __attribute__((unused)) = (const void *)(init_fn)
