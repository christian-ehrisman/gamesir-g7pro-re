#include <stdio.h>
#include <string.h>
#include "g7_store.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

/* First 101 bytes of the v2.55 full-backup VM partition (0xfc000). */
static const uint8_t stock_vm[101] = {
    0x55, 0xaa, 0xaa, 0x55,
    0x14, 0x07, 0x30, 0x00, 0x55, 0xaa, 0x78,
    0x14, 0x08, 0x30, 0x00, 0x55, 0xaa, 0x78,
    0xad, 0x5c, 0x80, 0x00, 0x30, 0xfc, 0x2e, 0xfc, 0xc0, 0x0a, 0x01, 0x00,
    0x3f, 0x5d, 0x40, 0x01, 0x76, 0xfa, 0xfa, 0xff, 0xfc, 0xff, 0x78, 0x00,
    0x78, 0x00, 0xfc, 0xff, 0x02, 0x00, 0x29, 0x00, 0x7e, 0x00, 0xfd, 0xff,
    0x9e, 0x09, 0x10, 0x00, 0x5b,
    0x00, 0x09, 0x10, 0x00, 0x00,
    0xa1, 0x06, 0x50, 0x00, 0x55, 0xaa, 0x00, 0x56, 0x00,
    0xb8, 0x07, 0x30, 0x00, 0x55, 0xaa, 0x56,
    0x14, 0x07, 0x30, 0x00, 0x55, 0xaa, 0x78,
    0x99, 0x08, 0x30, 0x00, 0x55, 0xaa, 0x57,
    0x14, 0x08, 0x30, 0x00, 0x55, 0xaa, 0x78,
};

static int payload_eq(const uint8_t *p, unsigned len, const uint8_t *exp,
                      unsigned exp_len)
{
    return len == exp_len && (len == 0 || memcmp(p, exp, len) == 0);
}

int main(void)
{
    /* CRC primitives. */
    static const uint8_t digits[] = "123456789";
    /* Stock crc16-ccitt uses init 0 (not 0xffff) before taking the low byte. */
    CHECK(g7_store_crc8(digits, 9) == 0xc3);
    CHECK(g7_store_crc32(digits, 9) == 0xcbf43926u);

    /* Layout constants against the verified backup. */
    CHECK(G7_FLASH_SIZE == 0x100000u);
    CHECK(G7_VM_OFFSET == 0xfc000u && G7_VM_SIZE == 0x2000u);
    CHECK(G7_BTIF_OFFSET == 0xfe000u && G7_BTIF_SIZE == 0x1000u);
    CHECK(G7_KEYMAC_OFFSET == 0xff000u && G7_KEYMAC_SIZE == 0x1000u);
    CHECK(G7_FLASH_SLOTB_DIR_OFFSET == 0x86020u);
    CHECK(G7_FLASH_SLOTB_APP_OFFSET == 0x860e0u);
    CHECK(G7_FLASH_SLOTB_APP_SIZE == 0x5fa04u);
    CHECK(G7_FLASH_SLOTB_CFG_OFFSET == 0xe5ae4u);
    CHECK(G7_FLASH_SLOTB_CFG_SIZE == 900u);

    /* Validate the real stock VM image. */
    uint8_t vm[G7_VM_SIZE];
    memset(vm, 0xff, sizeof(vm));
    memcpy(vm, stock_vm, sizeof(stock_vm));
    CHECK(g7_store_vm_validate(vm, sizeof(vm)) == 11);

    /* Iteration order matches the on-flash record sequence. */
    uint16_t ids[11];
    for (unsigned i = 0; i < 11; i++) {
        const uint8_t *p = 0;
        unsigned len = 0;
        ids[i] = 0;
        CHECK(g7_store_vm_get(vm, sizeof(vm), i, &ids[i], &p, &len) == 1);
        CHECK(p != 0);
    }
    CHECK(ids[0] == 7 && ids[1] == 8 && ids[2] == 0x5c && ids[3] == 0x5d);
    CHECK(ids[4] == 9 && ids[5] == 9 && ids[6] == 6);
    CHECK(ids[7] == 7 && ids[8] == 7 && ids[9] == 8 && ids[10] == 8);
    CHECK(g7_store_vm_get(vm, sizeof(vm), 11, 0, 0, 0) == 0);

    /* Latest-record lookup for each ID in the stock VM. */
    const uint8_t *p = 0;
    unsigned len = 0;
    static const uint8_t id6[] = {0x55, 0xaa, 0x00, 0x56, 0x00};
    static const uint8_t id78[] = {0x55, 0xaa, 0x78};
    static const uint8_t id9[] = {0x00};
    static const uint8_t id5c[] = {0x30, 0xfc, 0x2e, 0xfc, 0xc0, 0x0a, 0x01, 0x00};
    static const uint8_t id5d[] = {
        0x76, 0xfa, 0xfa, 0xff, 0xfc, 0xff, 0x78, 0x00, 0x78, 0x00,
        0xfc, 0xff, 0x02, 0x00, 0x29, 0x00, 0x7e, 0x00, 0xfd, 0xff
    };
    CHECK(g7_store_vm_find(vm, sizeof(vm), 6, &p, &len) == 1);
    CHECK(payload_eq(p, len, id6, sizeof(id6)));
    CHECK(g7_store_vm_find(vm, sizeof(vm), 7, &p, &len) == 1);
    CHECK(payload_eq(p, len, id78, sizeof(id78)));
    CHECK(g7_store_vm_find(vm, sizeof(vm), 8, &p, &len) == 1);
    CHECK(payload_eq(p, len, id78, sizeof(id78)));
    CHECK(g7_store_vm_find(vm, sizeof(vm), 9, &p, &len) == 1);
    CHECK(payload_eq(p, len, id9, sizeof(id9)));
    CHECK(g7_store_vm_find(vm, sizeof(vm), 0x5c, &p, &len) == 1);
    CHECK(payload_eq(p, len, id5c, sizeof(id5c)));
    CHECK(g7_store_vm_find(vm, sizeof(vm), 0x5d, &p, &len) == 1);
    CHECK(payload_eq(p, len, id5d, sizeof(id5d)));
    CHECK(g7_store_vm_find(vm, sizeof(vm), 10, &p, &len) == 0);
    CHECK(g7_store_vm_find(vm, sizeof(vm), 0x0f00, &p, &len) == 0);

    /* Corruption / truncation detection. */
    uint8_t bad[G7_VM_SIZE];
    memcpy(bad, vm, sizeof(bad));
    bad[8] ^= 0x01; /* corrupt first id7 payload */
    CHECK(g7_store_vm_validate(bad, sizeof(bad)) == -3);
    memcpy(bad, vm, sizeof(bad));
    bad[0] = 0;
    CHECK(g7_store_vm_validate(bad, sizeof(bad)) == -1);
    /* Truncate mid-record (within 0x1e header/payload span). */
    CHECK(g7_store_vm_validate(vm, 0x1a) == -2);
    CHECK(g7_store_vm_validate(vm, 3) == -1);

    /* Format + encode + append + duplicate supersede. */
    uint8_t buf[G7_VM_SIZE];
    CHECK(g7_store_vm_format(buf, sizeof(buf)) == 0);
    CHECK(buf[0] == 0x55 && buf[1] == 0xaa && buf[2] == 0xaa && buf[3] == 0x55);
    CHECK(buf[4] == 0xff && buf[G7_VM_SIZE - 1] == 0xff);
    CHECK(g7_store_vm_validate(buf, sizeof(buf)) == 0);

    uint8_t rec[G7_VM_HEADER_SIZE + 8];
    CHECK(g7_store_vm_encode(rec, sizeof(rec), 7, id78, sizeof(id78)) == 7);
    CHECK(rec[0] == 0x14 && rec[1] == 0x07 && rec[2] == 0x30 && rec[3] == 0x00);
    CHECK(memcmp(rec + 4, id78, sizeof(id78)) == 0);
    CHECK(g7_store_vm_encode(rec, 5, 7, id78, sizeof(id78)) < 0); /* short out */
    CHECK(g7_store_vm_encode(rec, sizeof(rec), 0x1000, id78, 3) < 0); /* id */
    CHECK(g7_store_vm_encode(rec, sizeof(rec), 7, 0, 3) < 0); /* null payload */
    /* Zero-length payload is valid (crc8 of empty = 0). */
    CHECK(g7_store_vm_encode(rec, sizeof(rec), 0x40, id78, 0) == 4);
    CHECK(rec[0] == 0 && rec[1] == 0x40 && rec[2] == 0 && rec[3] == 0);

    int off = g7_store_vm_append(buf, sizeof(buf), 7, id78, sizeof(id78));
    CHECK(off == 4);
    CHECK(g7_store_vm_validate(buf, sizeof(buf)) == 1);
    CHECK(g7_store_vm_find(buf, sizeof(buf), 7, &p, &len) == 1);
    CHECK(payload_eq(p, len, id78, sizeof(id78)));

    static const uint8_t old7[] = {0x55, 0xaa, 0x56};
    off = g7_store_vm_append(buf, sizeof(buf), 7, old7, sizeof(old7));
    CHECK(off == 11);
    CHECK(g7_store_vm_validate(buf, sizeof(buf)) == 2);
    /* Latest wins regardless of payload content. */
    CHECK(g7_store_vm_find(buf, sizeof(buf), 7, &p, &len) == 1);
    CHECK(payload_eq(p, len, old7, sizeof(old7)));

    /* Overflow leaves the buffer unchanged. */
    unsigned full_len = 18; /* exact end of the two 7-byte records */
    uint8_t before = buf[17];
    CHECK(g7_store_vm_append(buf, full_len, 8, id78, sizeof(id78)) == -3);
    CHECK(buf[17] == before);
    /* Max payload 0xfff with id 0xfff encodes the all-ones field. */
    uint8_t maxrec[G7_VM_HEADER_SIZE + G7_VM_MAX_PAYLOAD];
    static const uint8_t zeros[G7_VM_MAX_PAYLOAD];
    CHECK(g7_store_vm_encode(maxrec, sizeof(maxrec), 0xfff, zeros,
                             G7_VM_MAX_PAYLOAD) == 4 + 0xfff);
    CHECK(maxrec[1] == 0xff && maxrec[2] == 0xff && maxrec[3] == 0xff);
    CHECK(g7_store_vm_encode(maxrec, sizeof(maxrec), 0xfff, zeros,
                             G7_VM_MAX_PAYLOAD + 1) < 0);

    /* Preserve map: boot copies, active header, slot-B dir, VM/BTIF/keymac. */
    CHECK(g7_store_flash_preserved(0x00000, 0x1000) == 1);
    CHECK(g7_store_flash_preserved(0x01000, 0x1000) == 1);
    CHECK(g7_store_flash_preserved(0x10000, 0x1000) == 1);
    CHECK(g7_store_flash_preserved(0x86020, 0xc0) == 1);
    CHECK(g7_store_flash_preserved(0xfc000, 0x2000) == 1);
    CHECK(g7_store_flash_preserved(0xfe000, 0x1000) == 1);
    CHECK(g7_store_flash_preserved(0xff000, 0x1000) == 1);
    CHECK(g7_store_flash_preserved(0x11000, 0x1000) == 0);
    CHECK(g7_store_flash_preserved(0x860e0, 0x100) == 0);
    CHECK(g7_store_flash_preserved(0xe5ae4, 900) == 0);
    CHECK(g7_store_flash_preserved(0x085ff0, 0x40) == 1); /* overlap edge */
    CHECK(g7_store_flash_preserved(0x0, 0) == 0);
    CHECK(g7_store_flash_preserved(G7_FLASH_SIZE, 0x10) == 0);
    /* Range extending past end still intersects key_mac. */
    CHECK(g7_store_flash_preserved(0xff800, 0x10000) == 1);

    printf("test_store: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
