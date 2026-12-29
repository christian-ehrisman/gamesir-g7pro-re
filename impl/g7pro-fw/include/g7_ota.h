#ifndef G7_OTA_H
#define G7_OTA_H

#include <stdint.h>

/* Two-slot firmware update from the running firmware (notes/27).
 *
 * The JLFS header at 0x10000 lists two app slots: A (header 0x11000) and
 * B (header 0x86000).  A slot is a 32-byte directory header (ENC key 0xFFFF)
 * followed by the SFC stream.  The stream cipher is keyed relative to the
 * stream start, so the same bytes work in either slot.
 *
 * Header (decoded): u16 hcrc = crc16(bytes 2..31), u16 dcrc (plain stream),
 * u16 enc_crc (stored stream), u16 version, u32 size (stream bytes),
 * flags 0xFF, resvd 0xFF, idx 0xFFFF, 16 x 0xFF name.
 * The SDK's dual-bank updater (cpu/br23/liba/update.a) writes the new slot's
 * header last with version = running version + 1.  We do the same and then
 * zero the running slot's header (as stock v2.55 did to slot A), so exactly
 * one slot is valid afterwards and at every step at least one slot boots.
 *
 * Everything here is hardware-independent; flash access goes through
 * g7_ota_flash_t (target: SDK norflash routines, tests: simulated NOR). */

#define G7_OTA_SLOT_A    0x11000u
#define G7_OTA_SLOT_B    0x86000u
#define G7_OTA_SLOT_MAX  0x75000u   /* A spans [0x11000,0x86000); B gets the same */
#define G7_OTA_LIMIT     0xFC000u   /* VM, BTIF, key_mac start here: never written */
#define G7_OTA_SECTOR    0x1000u
#define G7_OTA_PAGE      0x100u
#define G7_OTA_HDR       32u

#define G7_OTA_E_STATE   (-1)   /* call not valid in this state */
#define G7_OTA_E_ARG     (-2)   /* bad length/offset/order */
#define G7_OTA_E_RANGE   (-3)   /* write guard refused the address */
#define G7_OTA_E_FLASH   (-4)   /* erase/program/read reported failure */
#define G7_OTA_E_VERIFY  (-5)   /* read-back differs from what was written */
#define G7_OTA_E_CRC     (-6)   /* image crc32 or stream crc16 mismatch */
#define G7_OTA_E_HDR     (-7)   /* image header invalid or size mismatch */

enum { G7_OTA_IDLE = 0, G7_OTA_RECV, G7_OTA_VERIFIED, G7_OTA_DONE };

typedef struct {
    uint16_t dcrc;      /* crc16 of the decrypted stream */
    uint16_t enc_crc;   /* crc16 of the stream as stored */
    uint16_t version;
    uint32_t size;      /* stream bytes after the header */
} g7_ota_hdr_t;

typedef struct {
    int (*read)(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len);
    int (*erase)(void *ctx, uint32_t addr);   /* one 4 KiB sector */
    int (*program)(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len);
    void *ctx;
} g7_ota_flash_t;

typedef struct {
    int      state;
    uint32_t running;   /* header address of the slot we run from */
    uint32_t target;    /* header address of the slot being written */
    uint32_t total;     /* image bytes: 32-byte header + stream */
    uint32_t want_crc;  /* zlib crc32 of the whole image */
    uint32_t crc;       /* crc32 so far */
    uint32_t next;      /* next expected image offset */
    uint16_t new_version;
    uint8_t  hdr[G7_OTA_HDR];   /* image header, written last */
} g7_ota_t;

/* JieLi CRC16 (poly 0x1021, MSB first) and ENC keystream XOR. */
uint16_t g7_jl_crc16(const uint8_t *p, uint32_t n, uint16_t crc);
void g7_jl_enc(uint8_t *p, uint32_t n, uint16_t key);
/* zlib crc32, chainable: g7_ota_crc32(g7_ota_crc32(0, a), b) == crc32(a+b). */
uint32_t g7_ota_crc32(uint32_t crc, const uint8_t *p, uint32_t n);

/* 1 when raw (32 bytes as stored) is a valid slot header (fills h), else 0. */
int g7_ota_hdr_parse(const uint8_t raw[G7_OTA_HDR], g7_ota_hdr_t *h);
/* out = valid header in with a new version and header crc. 0 ok, -1 invalid. */
int g7_ota_hdr_with_version(const uint8_t in[G7_OTA_HDR], uint16_t version,
                            uint8_t out[G7_OTA_HDR]);

/* The other slot, or 0 when running is not a slot header address. */
uint32_t g7_ota_other_slot(uint32_t running);
/* 1 when [addr, addr+len) lies inside the target slot (never the running
 * slot, the boot chain or VM/BTIF/key_mac). */
int g7_ota_range_ok(uint32_t running, uint32_t addr, uint32_t len);

/* Start an update while running from `running`, whose header has version
 * running_version.  total = image bytes, crc32 = zlib crc32 of the image. */
int g7_ota_begin(g7_ota_t *o, uint32_t running, uint16_t running_version,
                 uint32_t total, uint32_t crc32);
/* One sector of the image: off = next expected offset, a multiple of 4096;
 * len = 4096, or the remainder for the last one.  Erases, programs and
 * reads back the sector.  The first 32 bytes (header) are kept, not written. */
int g7_ota_chunk(g7_ota_t *o, const g7_ota_flash_t *f, uint32_t off,
                 const uint8_t *data, uint32_t len);
/* After the last chunk: image crc32, header, size and the stored stream's
 * crc16 (read back from flash) must all match.  -> G7_OTA_VERIFIED. */
int g7_ota_finish(g7_ota_t *o, const g7_ota_flash_t *f);
/* Write the target header (new version) and zero the running header.
 * -> G7_OTA_DONE; the next boot runs the target slot. */
int g7_ota_commit(g7_ota_t *o, const g7_ota_flash_t *f);
void g7_ota_abort(g7_ota_t *o);

#endif /* G7_OTA_H */
