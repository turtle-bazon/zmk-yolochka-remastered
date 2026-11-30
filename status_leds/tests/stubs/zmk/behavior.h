#pragma once

#include <stdint.h>

/* Stand-in for ZMK's behaviour binding types. */

struct zmk_behavior_binding {
    const char *behavior_dev;
    uint32_t param1;
    uint32_t param2;
};

struct zmk_behavior_binding_event {
    int64_t position;
    int64_t timestamp;
    uint8_t layer;
    bool pressed;
};

#define ZMK_BEHAVIOR_OPAQUE 0
