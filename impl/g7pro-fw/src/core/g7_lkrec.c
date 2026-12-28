#include "g7_lkrec.h"

uint16_t g7_lkrec_crc16(const uint8_t *p, unsigned n)
{
    uint16_t crc = 0xFFFFu;
    while (n--) {
        crc ^= (uint16_t)(*p++) << 8;
        for (int i = 0; i < 8; i++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void g7_lkrec_encode(const g7_lkrec_t *r, uint8_t out[G7_LKREC_SIZE])
{
    out[0] = 'G';
    out[1] = 'K';
    out[2] = G7_LKREC_VERSION;
    out[3] = r->id;
    for (int i = 0; i < 6; i++) {
        out[4 + i] = r->addr[i];
    }
    for (int i = 0; i < 16; i++) {
        out[10 + i] = r->key[i];
    }
    out[26] = (uint8_t)r->seq;
    out[27] = (uint8_t)(r->seq >> 8);
    out[28] = (uint8_t)(r->seq >> 16);
    out[29] = r->role;
    uint16_t c = g7_lkrec_crc16(out, 30);
    out[30] = (uint8_t)c;
    out[31] = (uint8_t)(c >> 8);
}

int g7_lkrec_decode(const uint8_t in[G7_LKREC_SIZE], g7_lkrec_t *r)
{
    int ff = 1;
    for (unsigned i = 0; i < G7_LKREC_SIZE; i++) {
        if (in[i] != 0xFFu) {
            ff = 0;
            break;
        }
    }
    if (ff) {
        return 0;
    }
    if (in[0] != 'G' || in[1] != 'K' || (in[2] != 1u && in[2] != G7_LKREC_VERSION)) {
        return -1;
    }
    uint16_t c = (uint16_t)(in[30] | (in[31] << 8));
    if (c != g7_lkrec_crc16(in, 30)) {
        return -1;
    }
    r->id = in[3];
    for (int i = 0; i < 6; i++) {
        r->addr[i] = in[4 + i];
    }
    for (int i = 0; i < 16; i++) {
        r->key[i] = in[10 + i];
    }
    r->seq = (uint32_t)in[26] | ((uint32_t)in[27] << 8) | ((uint32_t)in[28] << 16);
    if (in[2] == 1u) {
        /* v1: byte 29 is the seq high byte; keep seq in 24 bits. */
        r->seq = in[29] ? G7_LKREC_SEQ_MAX : r->seq;
        r->role = G7_LKREC_ROLE_HOST;
    } else {
        r->role = in[29];
    }
    return 1;
}
