/*
 * transporter_proto.h - Mac-facing data channel on CDC interface 1.
 *
 * Adapted from FM-1 Transporter (MIT, Copyright (c) 2026 kurogedelic).
 * See LICENSE.
 *
 * Requests are text lines; replies are text lines, and binary replies carry a
 * raw payload after a DATA line.  Core 0 answers `ping`, `rekey`, `status`,
 * `sstatus` and the Pico storage commands so the host can poll while core 1 is
 * busy keying or flashing the controller:
 *
 *   ping                         -> PONG
 *   rekey                        -> OK rekey, then reboot into USB_KEY mode
 *   status | sstatus             -> OK state=... phase=... uboot=... ...
 *   sloader <off> <len> <crc32>\n <len bytes>  (4096-aligned chunk, len=4096)
 *   simage  <off> <len> <crc32>\n <len bytes>  (4096-aligned chunk, len=4096)
 *   scommit <loader_len> <image_len> <app_addr>
 *                                -> OK state=PENDING loader_crc=... image_crc=...
 *   sflash                       -> OK rekey, watchdog reboot into forced KEY
 *   sclear                       -> OK | ERR
 *
 * Core 1 additionally handles diagnostics / PC-driven bring-up:
 *   info                         -> OK key=4317 type=3 id=CD7114 | ERR <why>
 *   runapp                       -> OK | ERR no-loader
 *   read <addr> <len>            -> DATA <len>\n <raw> END <crc32>\n | ERR <why>
 *   ldr <off> <len> <crc32>\n <raw>          upload br23loader.bin to RAM buffer
 *   wsec <addr> <crc32>\n <4096 raw bytes>   erase+write+verify one slot-B sector
 *   memw/memr/jump                           ROM-stage RAM diagnostics
 *
 * Controller writes are accepted only for whole 4 KiB sectors in
 * [0x86000, 0xFC000); see jieli_uboot.h.
 */
#ifndef G7P_TRANSPORTER_PROTO_H
#define G7P_TRANSPORTER_PROTO_H

/* core 0: feed bytes received on CDC 1; drain queued output; poll core0 work. */
void g7p_proto_rx(const char *buf, unsigned len);
void g7p_proto_drain(void);
void g7p_proto_core0_poll(void);

/* core 1: handle a pending controller request, if any. */
void g7p_proto_poll(void);

#endif /* G7P_TRANSPORTER_PROTO_H */
