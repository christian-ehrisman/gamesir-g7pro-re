#include <stdio.h>
#include <string.h>
#include "g7_lkrec.h"

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void)
{
    /* CRC16-CCITT (0xFFFF init) check value for "123456789". */
    CHECK(g7_lkrec_crc16((const uint8_t *)"123456789", 9) == 0x29B1);

    /* Region: 4 page-aligned slots inside the last 256 B, never crossing. */
    CHECK(G7_LKREC_REGION_BASE == 0x1F00u && G7_LKREC_REGION_END == 0x2000u);
    for (unsigned s = 0; s < G7_LKREC_SLOTS; s++) {
        uint16_t a = g7_lkrec_slot_addr(s);
        CHECK(a % 32u == 0u);
        CHECK(a >= G7_LKREC_REGION_BASE && a + G7_LKREC_SIZE <= G7_LKREC_REGION_END);
    }

    g7_lkrec_t r = {0}, o;
    r.id = 0;
    for (int i = 0; i < 6; i++) r.addr[i] = (uint8_t)(0x10 + i);
    for (int i = 0; i < 16; i++) r.key[i] = (uint8_t)(0xA0 + i);
    r.seq = 0x00020304u;
    r.role = G7_LKREC_ROLE_DONGLE;
    uint8_t b[32];
    g7_lkrec_encode(&r, b);
    CHECK(b[0] == 'G' && b[1] == 'K' && b[2] == G7_LKREC_VERSION);
    memset(&o, 0, sizeof(o));
    CHECK(g7_lkrec_decode(b, &o) == 1);
    CHECK(o.id == r.id && o.seq == r.seq && o.role == G7_LKREC_ROLE_DONGLE);
    CHECK(memcmp(o.addr, r.addr, 6) == 0 && memcmp(o.key, r.key, 16) == 0);

    /* Every single-byte corruption is rejected. */
    int all_rejected = 1;
    for (int i = 0; i < 32; i++) {
        uint8_t c[32];
        memcpy(c, b, 32);
        c[i] ^= 0x01;
        if (g7_lkrec_decode(c, &o) != -1) all_rejected = 0;
    }
    CHECK(all_rejected);

    /* v1 page (seq in 26..29, no role) still decodes, as role HOST. */
    {
        uint8_t v1[32];
        g7_lkrec_t h = r;
        h.role = 0x07;           /* lands in byte 29 = seq high byte */
        h.seq = 0x00000042u;
        g7_lkrec_encode(&h, v1);
        v1[2] = 1u;
        v1[29] = 0u;
        uint16_t c = g7_lkrec_crc16(v1, 30);
        v1[30] = (uint8_t)c;
        v1[31] = (uint8_t)(c >> 8);
        memset(&o, 0, sizeof(o));
        CHECK(g7_lkrec_decode(v1, &o) == 1);
        CHECK(o.role == G7_LKREC_ROLE_HOST && o.seq == 0x42u);
        CHECK(memcmp(o.addr, r.addr, 6) == 0 && memcmp(o.key, r.key, 16) == 0);
        /* Unknown version 3 is rejected. */
        v1[2] = 3u;
        c = g7_lkrec_crc16(v1, 30);
        v1[30] = (uint8_t)c;
        v1[31] = (uint8_t)(c >> 8);
        CHECK(g7_lkrec_decode(v1, &o) == -1);
    }

    /* Erased page = empty; anything else unknown = corrupt. */
    memset(b, 0xFF, 32);
    CHECK(g7_lkrec_decode(b, &o) == 0);
    memset(b, 0x00, 32);
    CHECK(g7_lkrec_decode(b, &o) == -1);

    printf("test_lkrec: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
