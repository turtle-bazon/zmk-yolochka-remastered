/*
 * Copyright (c) 2024 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_behavior_status_leds_bt_clear

#include <zephyr/device.h>
#include <drivers/behavior.h>
#include <zephyr/logging/log.h>

#include <zmk/behavior.h>
#include <zmk/status_leds.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int on_bt_clear_binding_pressed(struct zmk_behavior_binding *binding,
                                       struct zmk_behavior_binding_event event) {
    /* Wrapped rather than bound to &bt BT_CLR directly: ZMK's own bt behavior
     * raises no event, so the status LEDs could not see the clear. The driver
     * does the clearing itself, so it knows the profile before and after. */
    zmk_status_leds_clear_profile();
    return ZMK_BEHAVIOR_OPAQUE;
}

static int on_bt_clear_binding_released(struct zmk_behavior_binding *binding,
                                        struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api bt_clear_driver_api = {
    .binding_pressed = on_bt_clear_binding_pressed,
    .binding_released = on_bt_clear_binding_released,
};

#define BT_CLEAR_INST(n)                                                                           \
    BEHAVIOR_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &bt_clear_driver_api);

DT_INST_FOREACH_STATUS_OKAY(BT_CLEAR_INST)

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
