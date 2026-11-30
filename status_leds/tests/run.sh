#!/bin/sh
# Host tests for the status LED driver. The real driver source is compiled
# against stubs for Zephyr and ZMK, so the logic runs without hardware.
set -e

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=${TMPDIR:-/tmp}/test_status_leds

cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter \
    -I "$here/stubs" -I "$here/../include" \
    -o "$out" "$here/test_status_leds.c"

"$out"
