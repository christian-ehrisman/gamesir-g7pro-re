/* Host tests for the two-slot update core (src/core/g7_ota.c) on a simulated
 * 1 MiB NOR flash: erase sets 4 KiB to 0xFF, program can only clear bits. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g7_ota.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define FLASH_SIZE 0x100000u

typedef struct {
    uint8_t mem[FLASH_SIZE];
    uint8_t touched[FLASH_SIZE];   /* 1 = erased or programmed */
    uint32_t stuck_addr;           /* program leaves this byte at 0xFF (0 = off) */
    int fail_erase;
} sim_t;

static sim_t S;

static int sim_read(void *ctx, uint32_t addr, uint8_t *buf, uint32_t len)
{
    sim_t *s = ctx;
    if (addr + len > FLASH_SIZE) return -1;
    memcpy(buf, s->mem + addr, len);
    return 0;
}

static int sim_erase(void *ctx, uint32_t addr)
{
    sim_t *s = ctx;
    if (s->fail_erase || (addr & 0xFFFu) || addr >= FLASH_SIZE) return -1;
    memset(s->mem + addr, 0xFF, 0x1000);
    memset(s->touched + addr, 1, 0x1000);
    return 0;
}

static int sim_program(void *ctx, uint32_t addr, const uint8_t *buf, uint32_t len)
{
    sim_t *s = ctx;
    if (addr + len > FLASH_SIZE) return -1;
    /* one call must stay within one 256-byte page */
    if ((addr & ~0xFFu) != ((addr + len - 1u) & ~0xFFu)) return -1;
    for (uint32_t i = 0; i < len; i++) {
        if (s->stuck_addr && addr + i == s->stuck_addr) continue;
        s->mem[addr + i] &= buf[i];
        s->touched[addr + i] = 1;
    }
    return 0;
}

static const g7_ota_flash_t F = { sim_read, sim_erase, sim_program, &S };

/* A slot header (as stored) for a stream. */
static void make_hdr(uint8_t out[32], const uint8_t *stream, uint32_t size, uint16_t version)
{
    uint8_t d[32];
    memset(d, 0xFF, sizeof d);
    uint16_t dcrc = 0x1234, ec = g7_jl_crc16(stream, size, 0);
    d[2] = (uint8_t)dcrc; d[3] = (uint8_t)(dcrc >> 8);
    d[4] = (uint8_t)ec;   d[5] = (uint8_t)(ec >> 8);
    d[6] = (uint8_t)version; d[7] = (uint8_t)(version >> 8);
    d[8] = (uint8_t)size; d[9] = (uint8_t)(size >> 8);
    d[10] = (uint8_t)(size >> 16); d[11] = (uint8_t)(size >> 24);
    uint16_t hc = g7_jl_crc16(d + 2, 30, 0);
    d[0] = (uint8_t)hc; d[1] = (uint8_t)(hc >> 8);
    g7_jl_enc(d, 32, 0xFFFF);
    memcpy(out, d, 32);
}

static uint8_t *make_image(uint32_t size, uint16_t version, uint32_t seed, uint32_t *total)
{
    uint8_t *img = malloc(32 + size);
    srand(seed);
    for (uint32_t i = 0; i < size; i++) img[32 + i] = (uint8_t)rand();
    make_hdr(img, img + 32, size, version);
    *total = 32 + size;
    return img;
}

/* Flash like the stock unit: slot B valid (version 0), slot A zeroed head. */
static void flash_init(void)
{
    memset(&S, 0, sizeof S);
    srand(7);
    for (uint32_t i = 0; i < FLASH_SIZE; i++) S.mem[i] = (uint8_t)rand();
    memset(S.mem + 0x11000, 0, 40);
    uint32_t bt;
    uint8_t *b = make_image(0x30000, 0, 99, &bt);
    memcpy(S.mem + 0x86000, b, bt);
    free(b);
}

static int send_all(g7_ota_t *o, const uint8_t *img, uint32_t total)
{
    for (uint32_t off = 0; off < total; off += 0x1000) {
        uint32_t n = total - off < 0x1000 ? total - off : 0x1000;
        int rc = g7_ota_chunk(o, &F, off, img + off, n);
        if (rc) return rc;
    }
    return 0;
}

static void test_primitives(void)
{
    CHECK(g7_jl_crc16((const uint8_t *)"123456789", 9, 0) == 0x31C3);  /* XMODEM */
    CHECK(g7_ota_crc32(0, (const uint8_t *)"123456789", 9) == 0xCBF43926u);
    CHECK(g7_ota_crc32(g7_ota_crc32(0, (const uint8_t *)"1234", 4),
                       (const uint8_t *)"56789", 5) == 0xCBF43926u);

    uint8_t s[100], h[32], h2[32];
    memset(s, 0x5A, sizeof s);
    make_hdr(h, s, sizeof s, 3);
    g7_ota_hdr_t p;
    CHECK(g7_ota_hdr_parse(h, &p) == 1);
    CHECK(p.version == 3 && p.size == 100 && p.enc_crc == g7_jl_crc16(s, 100, 0) && p.dcrc == 0x1234);
    CHECK(g7_ota_hdr_with_version(h, 0x0102, h2) == 0);
    CHECK(g7_ota_hdr_parse(h2, &p) == 1 && p.version == 0x0102 && p.size == 100);
    h2[9] ^= 1;
    CHECK(g7_ota_hdr_parse(h2, &p) == 0);                 /* header crc */
    uint8_t z[32] = {0}, ff[32];
    memset(ff, 0xFF, sizeof ff);
    CHECK(g7_ota_hdr_parse(z, &p) == 0);                  /* zeroed slot */
    CHECK(g7_ota_hdr_parse(ff, &p) == 0);                 /* erased slot */
    CHECK(g7_ota_hdr_with_version(z, 1, h2) == -1);
}

static void test_range(void)
{
    uint32_t A = G7_OTA_SLOT_A, B = G7_OTA_SLOT_B;
    CHECK(g7_ota_other_slot(B) == A && g7_ota_other_slot(A) == B);
    CHECK(g7_ota_other_slot(0x10000) == 0);
    /* running B: only [0x11000, 0x86000) */
    CHECK(g7_ota_range_ok(B, A, 0x1000));
    CHECK(g7_ota_range_ok(B, 0x85000, 0x1000));
    CHECK(!g7_ota_range_ok(B, 0x85000, 0x1001));        /* into slot B */
    CHECK(!g7_ota_range_ok(B, 0x10000, 0x1000));        /* JLFS header */
    CHECK(!g7_ota_range_ok(B, 0x10FFF, 2));
    CHECK(!g7_ota_range_ok(B, B, 32));                  /* running header */
    CHECK(!g7_ota_range_ok(B, 0, 0x1000));
    CHECK(!g7_ota_range_ok(B, A, 0));
    CHECK(!g7_ota_range_ok(B, A, 0xFFFFFFFFu));
    /* running A: only [0x86000, 0xFB000) */
    CHECK(g7_ota_range_ok(A, B, 0x1000));
    CHECK(g7_ota_range_ok(A, 0xFA000, 0x1000));
    CHECK(!g7_ota_range_ok(A, 0xFB000, 0x1000));
    CHECK(!g7_ota_range_ok(A, 0xFC000, 0x1000));        /* VM */
    CHECK(!g7_ota_range_ok(A, 0xFE000, 0x10));          /* BTIF */
    CHECK(!g7_ota_range_ok(A, 0x85000, 0x1000));        /* running slot */
    CHECK(!g7_ota_range_ok(0x12345, A, 0x1000));
}

static int outside_changed(uint32_t lo, uint32_t hi, uint32_t hdr_ok)
{
    for (uint32_t i = 0; i < FLASH_SIZE; i++) {
        if (i >= lo && i < hi) continue;
        if (i >= hdr_ok && i < hdr_ok + 32) continue;
        if (S.touched[i]) return 1;
    }
    return 0;
}

static void test_update_b_to_a(void)
{
    flash_init();
    uint32_t total;
    uint8_t *img = make_image(0x4F123, 0, 1, &total);
    g7_ota_t o;
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, g7_ota_crc32(0, img, total)) == 0);
    CHECK(o.target == G7_OTA_SLOT_A);
    CHECK(g7_ota_commit(&o, &F) == G7_OTA_E_STATE);
    CHECK(send_all(&o, img, total) == 0);
    /* header not written yet: slot A not bootable, B untouched */
    g7_ota_hdr_t p;
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_A, &p) == 0);
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_B, &p) == 1 && p.version == 0);
    CHECK(g7_ota_finish(&o, &F) == 0 && o.state == G7_OTA_VERIFIED);
    CHECK(g7_ota_commit(&o, &F) == 0 && o.state == G7_OTA_DONE);
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_A, &p) == 1 && p.version == 1 && p.size == total - 32);
    CHECK(memcmp(S.mem + G7_OTA_SLOT_A + 32, img + 32, total - 32) == 0);
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_B, &p) == 0);
    static const uint8_t z[32];
    CHECK(memcmp(S.mem + G7_OTA_SLOT_B, z, 32) == 0);
    /* nothing outside slot A's written sectors and B's header was touched */
    uint32_t end = G7_OTA_SLOT_A + ((total + 0xFFFu) & ~0xFFFu);
    CHECK(!outside_changed(G7_OTA_SLOT_A, end, G7_OTA_SLOT_B));
    free(img);

    /* and back: running A (version 1) -> slot B gets version 2 */
    memset(S.touched, 0, sizeof S.touched);
    img = make_image(0x70000 - 32, 0, 2, &total);   /* biggest that fits */
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_A, 1, total, g7_ota_crc32(0, img, total)) == 0);
    CHECK(send_all(&o, img, total) == 0);
    CHECK(g7_ota_finish(&o, &F) == 0);
    CHECK(g7_ota_commit(&o, &F) == 0);
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_B, &p) == 1 && p.version == 2);
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_A, &p) == 0);
    end = G7_OTA_SLOT_B + ((total + 0xFFFu) & ~0xFFFu);
    CHECK(!outside_changed(G7_OTA_SLOT_B, end, G7_OTA_SLOT_A));
    for (uint32_t i = 0xFC000; i < FLASH_SIZE; i++) {
        if (S.touched[i]) { CHECK(!"VM/BTIF/key_mac touched"); break; }
    }
    free(img);
}

static void test_errors(void)
{
    uint32_t total;
    uint8_t *img = make_image(0x2100, 0, 3, &total);
    uint32_t crc = g7_ota_crc32(0, img, total);
    g7_ota_t o;

    flash_init();
    CHECK(g7_ota_begin(&o, 0x10000, 0, total, crc) == G7_OTA_E_ARG);
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, 0x75001, crc) == G7_OTA_E_ARG);
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, 63, crc) == G7_OTA_E_ARG);

    /* out of order / wrong length */
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, crc) == 0);
    CHECK(g7_ota_chunk(&o, &F, 0x1000, img + 0x1000, 0x1000) == G7_OTA_E_ARG);
    CHECK(g7_ota_chunk(&o, &F, 0, img, 0x800) == G7_OTA_E_ARG);
    CHECK(g7_ota_finish(&o, &F) == G7_OTA_E_STATE);
    CHECK(send_all(&o, img, total) == 0);
    CHECK(g7_ota_chunk(&o, &F, total, img, 1) == G7_OTA_E_ARG);

    /* image crc32 mismatch */
    flash_init();
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, crc ^ 1) == 0);
    CHECK(send_all(&o, img, total) == 0);
    CHECK(g7_ota_finish(&o, &F) == G7_OTA_E_CRC);
    CHECK(g7_ota_commit(&o, &F) == G7_OTA_E_STATE);

    /* a byte that does not program: caught by read-back, nothing committed */
    flash_init();
    S.stuck_addr = G7_OTA_SLOT_A + 0x1234;
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, crc) == 0);
    int rc = send_all(&o, img, total);
    CHECK(rc == G7_OTA_E_VERIFY || img[0x1234] == 0xFF);
    CHECK(o.state == G7_OTA_IDLE || img[0x1234] == 0xFF);
    g7_ota_hdr_t p;
    CHECK(g7_ota_hdr_parse(S.mem + G7_OTA_SLOT_B, &p) == 1);

    /* erase failure */
    flash_init();
    S.fail_erase = 1;
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, crc) == 0);
    CHECK(g7_ota_chunk(&o, &F, 0, img, 0x1000) == G7_OTA_E_FLASH);

    /* header size does not match the image length */
    flash_init();
    uint8_t *bad = malloc(total);
    memcpy(bad, img, total);
    make_hdr(bad, bad + 32, total - 32 - 1, 0);
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, g7_ota_crc32(0, bad, total)) == 0);
    CHECK(send_all(&o, bad, total) == 0);
    CHECK(g7_ota_finish(&o, &F) == G7_OTA_E_HDR);

    /* stream changed in flash after writing (stored crc16 check) */
    flash_init();
    CHECK(g7_ota_begin(&o, G7_OTA_SLOT_B, 0, total, crc) == 0);
    CHECK(send_all(&o, img, total) == 0);
    S.mem[G7_OTA_SLOT_A + 40] ^= 0x10;
    CHECK(g7_ota_finish(&o, &F) == G7_OTA_E_CRC);
    free(bad);
    free(img);
}

/* The real slot image (scripts/g7.sh pack) and the stock backup, if present. */
static void test_real_files(void)
{
    const char *bk = "../../binaries/g7pro-official/backups/controller-v255-full-flash.bin";
    FILE *fp = fopen(bk, "rb");
    if (fp) {
        static uint8_t fw[FLASH_SIZE];
        size_t n = fread(fw, 1, sizeof fw, fp);
        fclose(fp);
        CHECK(n == FLASH_SIZE);
        g7_ota_hdr_t p;
        CHECK(g7_ota_hdr_parse(fw + G7_OTA_SLOT_B, &p) == 1);
        CHECK(p.version == 0 && p.size == 0x68797 && p.enc_crc == 0xbdef && p.dcrc == 0x99bf);
        CHECK(g7_jl_crc16(fw + G7_OTA_SLOT_B + 32, p.size, 0) == p.enc_crc);
        CHECK(g7_ota_hdr_parse(fw + G7_OTA_SLOT_A, &p) == 0);
    } else {
        printf("test_ota: stock backup not found, skipped\n");
    }
    fp = fopen("build/g7pro-slot.bin", "rb");
    if (fp) {
        static uint8_t slot[G7_OTA_SLOT_MAX];
        size_t n = fread(slot, 1, sizeof slot, fp);
        fclose(fp);
        g7_ota_hdr_t p;
        CHECK(g7_ota_hdr_parse(slot, &p) == 1 && p.size + 32 == n && p.version == 0);
        CHECK(g7_jl_crc16(slot + 32, p.size, 0) == p.enc_crc);
    }
}

int main(void)
{
    test_primitives();
    test_range();
    test_update_b_to_a();
    test_errors();
    test_real_files();
    printf("test_ota: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
