# Copyright (c) 2024 The ZMK Contributors
# SPDX-License-Identifier: MIT
#
# The status LED driver belongs to this shield rather than to ZMK, so it is
# built here. Its Kconfig option depends on a WS2812 strip being present, so
# the driver is left out when the second LED group is not fitted.

if(CONFIG_ZMK_STATUS_LEDS)
    zephyr_library()
    zephyr_library_include_directories(
        ${CMAKE_CURRENT_SOURCE_DIR}/status_leds/include
        ${APPLICATION_SOURCE_DIR}/include
    )
    zephyr_library_sources(
        status_leds/src/status_leds.c
        status_leds/src/behavior_status_leds_garland.c
        status_leds/src/behavior_status_leds_batt_status.c
        status_leds/src/behavior_status_leds_bt_status.c
        status_leds/src/behavior_status_leds_bt_clear.c
        status_leds/src/behavior_status_leds_bt_clear_all.c
    )
endif()
