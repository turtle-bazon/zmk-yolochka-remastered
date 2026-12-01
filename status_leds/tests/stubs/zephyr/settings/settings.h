/*
 * Host-test stand-in for Zephyr's settings subsystem. Only the little the
 * status LED driver uses: saving one value, and the key comparison helper its
 * load handler needs.
 */

#pragma once

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <sys/types.h>

typedef ssize_t (*settings_read_cb)(void *cb_arg, void *data, size_t len);

/* Records the value the driver saved, so a test can load it back. */
int settings_save_one(const char *name, const void *value, size_t len);

/* Drops anything saved, as if the keyboard had been power cycled. */
void settings_stub_reset(void);

/* The key the driver last saved, NULL if nothing was saved. */
const char *settings_stub_key(void);

/* Delivers the saved value to a handler, as settings_load() does at boot.
 * Returns the handler's return code, or -ENOENT when nothing was saved. */
int settings_stub_load(void);

/* True when name is key, or key with a subtree after it; *next gets the rest. */
static inline bool settings_name_steq(const char *name, const char *key, const char **next) {
    size_t len = strlen(key);

    if (strncmp(name, key, len) != 0) {
        return false;
    }
    if (name[len] == '\0') {
        if (next) {
            *next = NULL;
        }
        return true;
    }
    if (name[len] != '/') {
        return false;
    }
    if (next) {
        *next = name + len + 1;
    }
    return true;
}

/* Where the driver's load handler is recorded, so settings_stub_load() can
 * call it the way settings_load() does at boot. */
extern const char *settings_stub_handler_key;
extern int (*settings_stub_handler_set)(const char *name, size_t len,
                                        settings_read_cb read_cb, void *cb_arg);

#define SETTINGS_STATIC_HANDLER_DEFINE(_name, _key, _h_get, _h_set, _h_commit, _h_export)          \
    static void settings_stub_register_##_name(void) __attribute__((constructor));                 \
    static void settings_stub_register_##_name(void) {                                             \
        settings_stub_handler_key = _key;                                                          \
        settings_stub_handler_set = _h_set;                                                        \
    }
