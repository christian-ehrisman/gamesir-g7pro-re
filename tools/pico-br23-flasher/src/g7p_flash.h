/*
 * g7p_flash.h - standalone auto-flash of the stored slot image into the G7 Pro.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * core 1: g7p_auto_flash_poll() is called from the host loop once UBOOT is
 *         mounted; when the Pico storage header is PENDING it uploads the
 *         loader, verifies the BR23 identity, writes/verifies slot B, and
 *         runs the new application.  It leaves a result flag for core 0.
 * core 0: g7p_flash_apply_result() marks the header DONE or FAILED with a
 *         safe Pico flash write (flash_safe_execute).
 */
#ifndef G7P_FLASH_H
#define G7P_FLASH_H

#include <stdbool.h>
#include <stdint.h>

enum {
    G7P_PHASE_IDLE = 0,
    G7P_PHASE_WAIT_KEY = 1,   /* forced USB_KEY: waiting for D+ low, then keying */
    G7P_PHASE_WAIT_UBOOT = 2, /* waiting for BR23 UBOOT enumeration/INQUIRY */
    G7P_PHASE_LOADER = 3,     /* uploading br23loader.bin to RAM 0x12000 */
    G7P_PHASE_INFO = 4,       /* checking chip key, device type, flash ID */
    G7P_PHASE_FLASH = 5,      /* erase/write/read-back verify slot B sectors */
    G7P_PHASE_RUN_APP = 6,
    G7P_PHASE_DONE = 7,
    G7P_PHASE_FAILED = 8,
};

typedef struct {
    volatile uint8_t phase;
    volatile uint16_t error;
    volatile uint32_t done_sectors;
    volatile uint32_t total_sectors;
    volatile uint32_t current_addr;
} g7p_progress_t;

extern g7p_progress_t g7p_progress;

/* Result communicated from core 1 to core 0: 0 none, 1 success, 2 failure. */
extern volatile uint8_t g7p_flash_result;

/* Core 1: called in the host loop; starts auto-flash once UBOOT is ready. */
void g7p_auto_flash_poll(void);

/* Core 0: persists a pending auto-flash result into the storage header. */
void g7p_flash_apply_result(void);

/* True once core 1 has begun auto-flash. Core 0 refuses storage/header
 * changes until the sequence sets g7p_flash_result; g7p_flash_apply_result()
 * persists the result and then unlocks storage again. */
bool g7p_flash_locked(void);

/* True only after a successful RUN_APP. Core 1 must park its host loop then
 * (stopping TinyUSB host tasks) so a re-enumerating controller cannot trigger
 * a watchdog rekey race while core 0 persists DONE. On failure core 1 keeps
 * servicing the host/protocol so UBOOT stays usable for info/sflash. */
bool g7p_flash_core1_finished(void);

const char *g7p_phase_name(uint8_t phase);

#endif /* G7P_FLASH_H */
