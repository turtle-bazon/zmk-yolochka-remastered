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

/* Shows the current Bluetooth profile now, holding its LED pattern long
 * enough to read. Returns 0 on success. */
int zmk_status_leds_show_profile(void);

/* Clears the bonds of the active profile and double blinks the LEDs that
 * report it, so the profile being cleared is visible. Returns 0 on success. */
int zmk_status_leds_clear_profile(void);

/* Clears every bonded profile and blinks all five LEDs four times. Returns 0
 * on success. */
int zmk_status_leds_clear_all_profiles(void);
