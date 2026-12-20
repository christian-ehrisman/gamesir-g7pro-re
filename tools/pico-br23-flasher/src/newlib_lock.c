/*
 * newlib_lock.c - newlib retargetable locks for the RP2040 firmware.
 *
 * The bundled ARM GCC toolchain disables newlib's built-in lock stubs
 * (patches/lib-weak-locks.patch), so every bare-metal image must supply the
 * retargetable lock API.  We back it with Pico SDK mutexes so printf/malloc
 * are safe across both cores and interrupts.
 *
 * Clean-room implementation for this project; see LICENSE for project terms.
 */

#include <sys/lock.h>
#include <stddef.h>

#include "pico/mutex.h"

/*
 * Newlib expects these global lock objects (see sys/lock.h).  The SDK's
 * auto_init_* macros declare them `static`, which would hide the symbols from
 * the linker, so place the same objects in `.mutex_array` explicitly.
 */
#define G7P_RECURSIVE_LOCK(name)                                          \
    recursive_mutex_t name __attribute__((section(".mutex_array"))) = {   \
        .core = { .spin_lock = (spin_lock_t *)1 },                        \
        .owner = 0,                                                       \
        .enter_count = 0                                                  \
    }

#define G7P_PLAIN_LOCK(name)                                              \
    mutex_t name __attribute__((section(".mutex_array")))

G7P_RECURSIVE_LOCK(__lock___sinit_recursive_mutex);
G7P_RECURSIVE_LOCK(__lock___sfp_recursive_mutex);
G7P_RECURSIVE_LOCK(__lock___atexit_recursive_mutex);
G7P_PLAIN_LOCK(__lock___at_quick_exit_mutex);
G7P_RECURSIVE_LOCK(__lock___malloc_recursive_mutex);
G7P_RECURSIVE_LOCK(__lock___env_recursive_mutex);
G7P_PLAIN_LOCK(__lock___tz_mutex);
G7P_PLAIN_LOCK(__lock___dd_hash_mutex);
G7P_PLAIN_LOCK(__lock___arc4random_mutex);

void __retarget_lock_init(_LOCK_T lock) {
    mutex_init((mutex_t *)lock);
}

void __retarget_lock_init_recursive(_LOCK_T lock) {
    recursive_mutex_init((recursive_mutex_t *)lock);
}

void __retarget_lock_close(_LOCK_T lock) {
    (void)lock;
}

void __retarget_lock_close_recursive(_LOCK_T lock) {
    (void)lock;
}

void __retarget_lock_acquire(_LOCK_T lock) {
    mutex_enter_blocking((mutex_t *)lock);
}

void __retarget_lock_acquire_recursive(_LOCK_T lock) {
    recursive_mutex_enter_blocking((recursive_mutex_t *)lock);
}

int __retarget_lock_try_acquire(_LOCK_T lock) {
    return mutex_try_enter((mutex_t *)lock, NULL) ? 1 : 0;
}

int __retarget_lock_try_acquire_recursive(_LOCK_T lock) {
    return recursive_mutex_try_enter((recursive_mutex_t *)lock, NULL) ? 1 : 0;
}

void __retarget_lock_release(_LOCK_T lock) {
    mutex_exit((mutex_t *)lock);
}

void __retarget_lock_release_recursive(_LOCK_T lock) {
    recursive_mutex_exit((recursive_mutex_t *)lock);
}
