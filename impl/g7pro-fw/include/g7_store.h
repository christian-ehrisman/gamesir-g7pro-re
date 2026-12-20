#ifndef G7_STORE_H
#define G7_STORE_H

#include <stddef.h>
#include <stdint.h>

/* Stock flash-map and VM/syscfg record store.
 *
 * Verified against the v2.55 1 MiB full backup and vendor disassembly
 * (notes/07-stock-firmware-re-map.md §4.8):
 *   - VM partition 0xfc000..0xfdfff (8 KiB): magic 55 aa aa 55 at 0xfc000,
 *     then records of {crc8, v[3]} + payload, where
 *       crc8 = crc16_ccitt(payload, poly 0x1021) & 0xff
 *       v    = b1 | b2<<8 | b3<<16
 *       id   = v & 0xfff      (1..127 used by the stock VM backend)
 *       len  = (v >> 12) & 0xfff
 *     Unused space is 0xff. Later records for the same ID supersede earlier
 *     ones (find returns the last match).
 *   - BTIF 0xfe000..0xfefff and key_mac 0xff000..0xfffff are preserved.
 */

#define G7_FLASH_SIZE              0x100000u

/* Preserved boot/header/partition regions (do not overwrite from custom FW). */
#define G7_FLASH_UBOOT0_OFFSET     0x00000u /* UBOOT header copy 0        */
#define G7_FLASH_UBOOT1_OFFSET     0x01000u /* UBOOT header copy 1        */
#define G7_FLASH_HDR_OFFSET        0x10000u /* active JLFS header + uboot */
#define G7_FLASH_HDR_SIZE          0x01000u

/* Active application slot B. */
#define G7_FLASH_SLOTB_DIR_OFFSET  0x86020u
#define G7_FLASH_SLOTB_DIR_SIZE    0x000c0u /* 0x86020..0x860df subentries */
#define G7_FLASH_SLOTB_APP_OFFSET  0x860e0u
#define G7_FLASH_SLOTB_APP_SIZE    0x5fa04u
#define G7_FLASH_SLOTB_CFG_OFFSET  0xe5ae4u
#define G7_FLASH_SLOTB_CFG_SIZE    900u

/* Non-app storage partitions. */
#define G7_VM_OFFSET               0xfc000u
#define G7_VM_SIZE                 0x02000u
#define G7_BTIF_OFFSET             0xfe000u
#define G7_BTIF_SIZE               0x01000u
#define G7_KEYMAC_OFFSET           0xff000u
#define G7_KEYMAC_SIZE             0x01000u

/* VM record framing. */
#define G7_VM_MAGIC                0x55aaaa55u /* bytes 55 aa aa 55 */
#define G7_VM_HEADER_SIZE          4u
#define G7_VM_MAX_PAYLOAD          0x0fffu

/* Returns crc16-ccitt(data) & 0xff (stock record header crc8). */
uint8_t g7_store_crc8(const uint8_t *data, unsigned len);

/* Returns reflected CRC-32 (poly 0xedb88320, init/final complement), used by
 * the host configuration protocol response framing. */
uint32_t g7_store_crc32(const uint8_t *data, unsigned len);

/* Write VM magic + 0xff padding over len bytes. Returns 0 on success. */
int g7_store_vm_format(uint8_t *buf, size_t len);

/* Validate a VM partition image. Returns record count (>=0) or negative:
 *   -1 bad magic, -2 truncated/bad record framing, -3 bad record crc8. */
int g7_store_vm_validate(const uint8_t *buf, size_t len);

/* Encode one record into out (4-byte header + payload). Returns total bytes
 * written (4 + payload_len, capped at 0xfff + 4) or negative on error. */
int g7_store_vm_encode(uint8_t *out, size_t out_len, uint16_t id,
                       const uint8_t *payload, unsigned payload_len);

/* Iterate record `index` (0-based). Returns 1 found, 0 end, negative malformed.
 * If payload_len is non-NULL it receives the record payload length. */
int g7_store_vm_get(const uint8_t *buf, size_t len, unsigned index,
                    uint16_t *id, const uint8_t **payload,
                    unsigned *payload_len);

/* Find the latest record for `id`. Returns 1 found, 0 absent, negative bad
 * image. */
int g7_store_vm_find(const uint8_t *buf, size_t len, uint16_t id,
                     const uint8_t **payload, unsigned *payload_len);

/* Append a record at the end of the existing records (caller must keep the
 * buffer's 0xff tail). Returns the byte offset of the new record or negative
 * (-1 malformed image, -2 invalid id/len, -3 not enough space). The buffer is
 * unchanged on failure. */
int g7_store_vm_append(uint8_t *buf, size_t len, uint16_t id,
                       const uint8_t *payload, unsigned payload_len);

/* Returns 1 when [offset, offset+len) intersects any preserved boot/header/
 * partition region, 0 otherwise. */
int g7_store_flash_preserved(uint32_t offset, uint32_t len);

#endif /* G7_STORE_H */
