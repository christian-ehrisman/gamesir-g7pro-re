/*
 * pio_host.h - G7 Pro-facing PIO USB host (BR23 UBOOT 4c4a:2342).
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * Runs entirely on core 1 after recovery.  TinyUSB host on rhport 1 with
 * Pico-PIO-USB on PIO1; GP0 = D+, GP1 = D-.  BOT commands are driven
 * directly over the MSC bulk endpoints (no TinyUSB MSC class).
 */
#ifndef G7P_PIO_HOST_H
#define G7P_PIO_HOST_H

#include <stdbool.h>
#include <stdint.h>

/* Takes GP0/GP1. Call immediately after g7p_recovery_release_bus().
 * host_first is true when D+ was already up at boot (no USB_KEY sent). */
void g7p_pio_host_start(bool host_first);

/* Services the host stack. Call continuously on core 1. */
void g7p_pio_host_task(void);

bool g7p_pio_host_mounted(void);

/* True once the mounted device answered INQUIRY as BR23 UBOOT1.00. */
bool g7p_host_uboot_ready(void);

/* One Bulk-Only Transport command to the mounted UBOOT (core 1 only).
 * buf must be word-aligned RAM; len == 0 means no data stage. */
bool g7p_host_bot(const uint8_t *cdb, uint8_t cdb_len, bool in, void *buf, uint16_t len,
                  uint32_t *got);

/* MSC Bulk-Only Mass Storage Reset + CLEAR_FEATURE(ENDPOINT_HALT) on both bulk
 * endpoints (core 1 only). Keeps an already-enumerated UBOOT/loader alive after
 * a failed bulk transfer instead of requiring a controller power-cycle. */
bool g7p_host_bot_reset(void);

/* Queues a one-letter console command for core 1 (safe to call from core 0). */
void g7p_pio_host_command(char c);

#endif /* G7P_PIO_HOST_H */
