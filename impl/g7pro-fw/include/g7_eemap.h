#ifndef G7_EEMAP_H
#define G7_EEMAP_H

#include <stdint.h>

/* 24C64 EEPROM areas custom firmware may write (AGENTS.md EEPROM rule).
 * All three were 0xFF in the stock backup (controller-eeprom-24c64-20261221.bin,
 * sha256 afc0314d...5f3d); stock data lives in 0x0000-0x0BFF (profiles),
 * 0x1600-0x18FF (factory cal incl. sensor record 0x1840) and 0x1A00-0x1BFF (BT).
 *
 *   A 0x0C00-0x15FF  2560 B  remap/config blob, first part   (approved 2026-12-22)
 *   B 0x1C00-0x1EFF   768 B  remap/config blob, second part  (approved 2026-12-22)
 *   C 0x1F00-0x1FFF   256 B  pairing 0x1F00, triggers 0x1F80, sticks 0x1FA0
 */
#define G7_EE_PAGE          32u
#define G7_EE_CFG_A_BASE    0x0C00u
#define G7_EE_CFG_A_END     0x1600u
#define G7_EE_CFG_B_BASE    0x1C00u
#define G7_EE_CFG_B_END     0x1F00u
#define G7_EE_OURS_BASE     0x1F00u
#define G7_EE_OURS_END      0x2000u

#define G7_EE_CFG_A_SIZE    (G7_EE_CFG_A_END - G7_EE_CFG_A_BASE)
#define G7_EE_CFG_SIZE      (G7_EE_CFG_A_SIZE + (G7_EE_CFG_B_END - G7_EE_CFG_B_BASE))

/* 1 if a page write of len bytes at addr is allowed: non-empty, at most one
 * page, no page straddle, entirely inside one allowed area. */
int g7_ee_write_allowed(uint16_t addr, uint16_t len);

/* Config-blob offset (0 .. G7_EE_CFG_SIZE-1) -> EEPROM address.  Both areas
 * start on a page boundary, so a page-aligned run of up to 32 bytes never
 * crosses from A into B.  Returns 0xFFFF when out of range. */
uint16_t g7_ee_cfg_addr(uint16_t off);

#endif
