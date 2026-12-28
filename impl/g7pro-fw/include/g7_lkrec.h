#ifndef G7_LKREC_H
#define G7_LKREC_H

#include <stdint.h>

/* Persistent BR/EDR pairing records in the 24C64 EEPROM.
 *
 * Region 0x1F00..0x1FFF (last 256 B) is erased (0xFF) in the stock
 * controller's EEPROM (backup controller-eeprom-24c64-20261221.bin) and far
 * from every stock record (0x0000..0x0BFF, 0x1600..0x18FF, 0x1A00..0x1BFF).
 * The EEPROM write driver refuses any address outside this region.
 *
 * One record per 32-byte EEPROM page (page writes never straddle a page):
 *   0 'G'  1 'K'  2 version  3 id  4..9 bd_addr  10..25 link key
 *   v1: 26..29 seq (LE, larger = newer)
 *   v2: 26..28 seq (LE, 24 bit)  29 role (G7_LKREC_ROLE_*)
 *   30..31 CRC16-CCITT(0..29) (LE)
 * An all-0xFF page is an empty slot.  v1 records (written before
 * 2026-12-23) decode as role HOST; encode always writes v2.
 *
 * role = which mode-switch side the pairing belongs to (notes/21): the
 * controller pages the newest pairing of the role its switch selects. */

#define G7_LKREC_REGION_BASE 0x1F00u
#define G7_LKREC_REGION_END  0x2000u
#define G7_LKREC_SLOTS       4u
#define G7_LKREC_SIZE        32u
#define G7_LKREC_VERSION     2u
#define G7_LKREC_SEQ_MAX     0x00FFFFFFu

#define G7_LKREC_ROLE_HOST   0u  /* PC / Mac / phone over BT */
#define G7_LKREC_ROLE_DONGLE 1u  /* our USB dongle */

typedef struct {
    uint8_t id;
    uint8_t addr[6];
    uint8_t key[16];
    uint32_t seq;   /* 24 bit */
    uint8_t role;   /* G7_LKREC_ROLE_* */
} g7_lkrec_t;

static inline uint16_t g7_lkrec_slot_addr(unsigned slot)
{
    return (uint16_t)(G7_LKREC_REGION_BASE + slot * G7_LKREC_SIZE);
}

uint16_t g7_lkrec_crc16(const uint8_t *p, unsigned n);
void g7_lkrec_encode(const g7_lkrec_t *r, uint8_t out[G7_LKREC_SIZE]);
/* 1 = valid record decoded, 0 = empty (all 0xFF), -1 = corrupt/unknown. */
int g7_lkrec_decode(const uint8_t in[G7_LKREC_SIZE], g7_lkrec_t *r);

#endif
