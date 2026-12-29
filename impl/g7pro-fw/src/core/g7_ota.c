/* Two-slot firmware update core (include/g7_ota.h, notes/27). */
#include "g7_ota.h"

#include <stddef.h>

uint16_t g7_jl_crc16(const uint8_t *p, uint32_t n, uint16_t crc)
{
    while (n--) {
        crc ^= (uint16_t)(*p++ << 8);
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void g7_jl_enc(uint8_t *p, uint32_t n, uint16_t key)
{
    while (n--) {
        *p++ ^= (uint8_t)key;
        key = (uint16_t)((key << 1) ^ ((key & 0x8000u) ? 0x1021u : 0u));
    }
}

uint32_t g7_ota_crc32(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return ~crc;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int g7_ota_hdr_parse(const uint8_t raw[G7_OTA_HDR], g7_ota_hdr_t *h)
{
    uint8_t d[G7_OTA_HDR];
    for (unsigned i = 0; i < G7_OTA_HDR; i++) {
        d[i] = raw[i];
    }
    g7_jl_enc(d, G7_OTA_HDR, 0xFFFFu);
    if (g7_jl_crc16(d + 2, G7_OTA_HDR - 2, 0) != rd16(d)) {
        return 0;
    }
    if (d[12] != 0xFF || d[13] != 0xFF || rd16(d + 14) != 0xFFFFu) {
        return 0;
    }
    for (unsigned i = 16; i < G7_OTA_HDR; i++) {
        if (d[i] != 0xFF) {
            return 0;
        }
    }
    uint32_t size = rd32(d + 8);
    if (size < G7_OTA_HDR || size > G7_OTA_SLOT_MAX - G7_OTA_HDR) {
        return 0;
    }
    if (h) {
        h->dcrc = rd16(d + 2);
        h->enc_crc = rd16(d + 4);
        h->version = rd16(d + 6);
        h->size = size;
    }
    return 1;
}

int g7_ota_hdr_with_version(const uint8_t in[G7_OTA_HDR], uint16_t version,
                            uint8_t out[G7_OTA_HDR])
{
    if (!g7_ota_hdr_parse(in, NULL)) {
        return -1;
    }
    uint8_t d[G7_OTA_HDR];
    for (unsigned i = 0; i < G7_OTA_HDR; i++) {
        d[i] = in[i];
    }
    g7_jl_enc(d, G7_OTA_HDR, 0xFFFFu);
    d[6] = (uint8_t)version;
    d[7] = (uint8_t)(version >> 8);
    uint16_t c = g7_jl_crc16(d + 2, G7_OTA_HDR - 2, 0);
    d[0] = (uint8_t)c;
    d[1] = (uint8_t)(c >> 8);
    g7_jl_enc(d, G7_OTA_HDR, 0xFFFFu);
    for (unsigned i = 0; i < G7_OTA_HDR; i++) {
        out[i] = d[i];
    }
    return 0;
}

uint32_t g7_ota_other_slot(uint32_t running)
{
    if (running == G7_OTA_SLOT_A) {
        return G7_OTA_SLOT_B;
    }
    if (running == G7_OTA_SLOT_B) {
        return G7_OTA_SLOT_A;
    }
    return 0;
}

int g7_ota_range_ok(uint32_t running, uint32_t addr, uint32_t len)
{
    uint32_t t = g7_ota_other_slot(running);
    if (!t || len == 0 || addr < t || addr - t >= G7_OTA_SLOT_MAX) {
        return 0;
    }
    if (len > G7_OTA_SLOT_MAX - (addr - t)) {
        return 0;               /* past the end of the target slot */
    }
    uint32_t end = addr + len;
    if (end > G7_OTA_LIMIT) {
        return 0;
    }
    /* The slots are disjoint ([A, B) and [B, B+max)), so a range inside the
     * target never touches the running slot; check anyway. */
    if (addr < running + G7_OTA_SLOT_MAX && end > running) {
        return 0;
    }
    return 1;
}

int g7_ota_begin(g7_ota_t *o, uint32_t running, uint16_t running_version,
                 uint32_t total, uint32_t crc32)
{
    uint32_t t = g7_ota_other_slot(running);
    if (!t) {
        return G7_OTA_E_ARG;
    }
    if (total < 2 * G7_OTA_HDR || total > G7_OTA_SLOT_MAX) {
        return G7_OTA_E_ARG;
    }
    o->state = G7_OTA_RECV;
    o->running = running;
    o->target = t;
    o->total = total;
    o->want_crc = crc32;
    o->crc = 0;
    o->next = 0;
    o->new_version = (uint16_t)(running_version + 1u);
    for (unsigned i = 0; i < G7_OTA_HDR; i++) {
        o->hdr[i] = 0xFF;
    }
    return 0;
}

void g7_ota_abort(g7_ota_t *o)
{
    o->state = G7_OTA_IDLE;
}

/* Program [addr, addr+len) one flash page at a time. */
static int program_pages(const g7_ota_flash_t *f, uint32_t addr,
                         const uint8_t *p, uint32_t len)
{
    while (len) {
        uint32_t n = G7_OTA_PAGE - (addr & (G7_OTA_PAGE - 1u));
        if (n > len) {
            n = len;
        }
        if (f->program(f->ctx, addr, p, n) != 0) {
            return G7_OTA_E_FLASH;
        }
        addr += n;
        p += n;
        len -= n;
    }
    return 0;
}

/* Compare flash [addr, addr+len) with p (or with 0xFF when p is NULL). */
static int compare(const g7_ota_flash_t *f, uint32_t addr, const uint8_t *p,
                   uint32_t len)
{
    uint8_t b[64];
    while (len) {
        uint32_t n = len < sizeof b ? len : (uint32_t)sizeof b;
        if (f->read(f->ctx, addr, b, n) != 0) {
            return G7_OTA_E_FLASH;
        }
        for (uint32_t i = 0; i < n; i++) {
            if (b[i] != (p ? p[i] : 0xFFu)) {
                return G7_OTA_E_VERIFY;
            }
        }
        addr += n;
        len -= n;
        if (p) {
            p += n;
        }
    }
    return 0;
}

int g7_ota_chunk(g7_ota_t *o, const g7_ota_flash_t *f, uint32_t off,
                 const uint8_t *data, uint32_t len)
{
    if (o->state != G7_OTA_RECV) {
        return G7_OTA_E_STATE;
    }
    uint32_t left = o->total - o->next;
    uint32_t want = left < G7_OTA_SECTOR ? left : G7_OTA_SECTOR;
    if (!data || off != o->next || len != want || len == 0) {
        return G7_OTA_E_ARG;
    }
    uint32_t addr = o->target + off;
    if (!g7_ota_range_ok(o->running, addr, G7_OTA_SECTOR)) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_RANGE;
    }
    if (f->erase(f->ctx, addr) != 0) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_FLASH;
    }
    uint32_t skip = 0;
    if (off == 0) {
        for (unsigned i = 0; i < G7_OTA_HDR; i++) {
            o->hdr[i] = data[i];
        }
        skip = G7_OTA_HDR;      /* header goes in last, at commit */
    }
    int rc = program_pages(f, addr + skip, data + skip, len - skip);
    if (rc == 0 && skip) {
        rc = compare(f, addr, NULL, skip);
    }
    if (rc == 0) {
        rc = compare(f, addr + skip, data + skip, len - skip);
    }
    if (rc != 0) {
        o->state = G7_OTA_IDLE;
        return rc;
    }
    o->crc = g7_ota_crc32(o->crc, data, len);
    o->next += len;
    return 0;
}

int g7_ota_finish(g7_ota_t *o, const g7_ota_flash_t *f)
{
    if (o->state != G7_OTA_RECV || o->next != o->total) {
        return G7_OTA_E_STATE;
    }
    if (o->crc != o->want_crc) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_CRC;
    }
    g7_ota_hdr_t h;
    if (!g7_ota_hdr_parse(o->hdr, &h) || h.size + G7_OTA_HDR != o->total) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_HDR;
    }
    /* The stored stream's crc16, read back from flash: what UBOOT checks. */
    uint8_t b[64];
    uint16_t c = 0;
    uint32_t addr = o->target + G7_OTA_HDR;
    for (uint32_t left = h.size; left;) {
        uint32_t n = left < sizeof b ? left : (uint32_t)sizeof b;
        if (f->read(f->ctx, addr, b, n) != 0) {
            o->state = G7_OTA_IDLE;
            return G7_OTA_E_FLASH;
        }
        c = g7_jl_crc16(b, n, c);
        addr += n;
        left -= n;
    }
    if (c != h.enc_crc) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_CRC;
    }
    o->state = G7_OTA_VERIFIED;
    return 0;
}

int g7_ota_commit(g7_ota_t *o, const g7_ota_flash_t *f)
{
    if (o->state != G7_OTA_VERIFIED) {
        return G7_OTA_E_STATE;
    }
    uint8_t nh[G7_OTA_HDR];
    if (g7_ota_hdr_with_version(o->hdr, o->new_version, nh) != 0) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_HDR;
    }
    if (!g7_ota_range_ok(o->running, o->target, G7_OTA_HDR)) {
        o->state = G7_OTA_IDLE;
        return G7_OTA_E_RANGE;
    }
    int rc = compare(f, o->target, NULL, G7_OTA_HDR);   /* still erased */
    if (rc == 0) {
        rc = program_pages(f, o->target, nh, G7_OTA_HDR);
    }
    if (rc == 0) {
        rc = compare(f, o->target, nh, G7_OTA_HDR);
    }
    if (rc != 0) {
        o->state = G7_OTA_IDLE;
        return rc;
    }
    /* Both slots are valid now; zero the running header so only the new one
     * is.  Programming only clears bits: no erase, the code stays intact. */
    static const uint8_t zero[G7_OTA_HDR];
    rc = program_pages(f, o->running, zero, G7_OTA_HDR);
    if (rc == 0) {
        rc = compare(f, o->running, zero, G7_OTA_HDR);
    }
    o->state = rc == 0 ? G7_OTA_DONE : G7_OTA_IDLE;
    return rc;
}
