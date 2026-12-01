/*
 * Copyright (c) 2024 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>

/* Switches the status LED group between its status display and the garland
 * animation. Returns 0 on success. */
int zmk_status_leds_toggle_garland(void);

/* True while the garland animation is showing. */
bool zmk_status_leds_garland_active(void);

/* Shows the battery level now, without waiting for a report to change, and
 * holds it long enough to read. Returns 0 on success. */
int zmk_status_leds_show_battery(void);

/* Shows the current Bluetooth profile now, blinking its colour long enough
 * to read. Returns 0 on success. */
int zmk_status_leds_show_profile(void);
