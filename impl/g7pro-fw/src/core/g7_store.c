#include "g7_store.h"

static uint16_t crc16_ccitt(const uint8_t *data, unsigned len)
{
    uint16_t crc = 0;
    for (unsigned i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (unsigned b = 0; b < 8; b++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

uint8_t g7_store_crc8(const uint8_t *data, unsigned len)
{
    return (uint8_t)(crc16_ccitt(data, len) & 0xffu);
}

uint32_t g7_store_crc32(const uint8_t *data, unsigned len)
{
    uint32_t crc = 0xffffffffu;
    for (unsigned i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8; b++) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xedb88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xffffffffu;
}

int g7_store_vm_format(uint8_t *buf, size_t len)
{
    if (buf == 0 || len < G7_VM_HEADER_SIZE) {
        return -1;
    }
    buf[0] = 0x55;
    buf[1] = 0xaa;
    buf[2] = 0xaa;
    buf[3] = 0x55;
    for (size_t i = G7_VM_HEADER_SIZE; i < len; i++) {
        buf[i] = 0xff;
    }
    return 0;
}

static int vm_check_record(const uint8_t *buf, size_t len, size_t off,
                           uint16_t *id_out, const uint8_t **payload_out,
                           unsigned *plen_out, size_t *next_out)
{
    if (off + G7_VM_HEADER_SIZE > len) {
        return -2;
    }
    uint8_t crc8 = buf[off];
    uint32_t v = (uint32_t)buf[off + 1] |
                 ((uint32_t)buf[off + 2] << 8) |
                 ((uint32_t)buf[off + 3] << 16);
    uint16_t id = (uint16_t)(v & 0x0fffu);
    unsigned plen = (unsigned)((v >> 12) & 0x0fffu);
    if (off + G7_VM_HEADER_SIZE + plen > len) {
        return -2;
    }
    const uint8_t *payload = buf + off + G7_VM_HEADER_SIZE;
    if (g7_store_crc8(payload, plen) != crc8) {
        return -3;
    }
    if (id_out != 0) {
        *id_out = id;
    }
    if (payload_out != 0) {
        *payload_out = payload;
    }
    if (plen_out != 0) {
        *plen_out = plen;
    }
    if (next_out != 0) {
        *next_out = off + G7_VM_HEADER_SIZE + plen;
    }
    return 0;
}

int g7_store_vm_validate(const uint8_t *buf, size_t len)
{
    if (buf == 0 || len < G7_VM_HEADER_SIZE) {
        return -1;
    }
    if (buf[0] != 0x55 || buf[1] != 0xaa || buf[2] != 0xaa || buf[3] != 0x55) {
        return -1;
    }
    int count = 0;
    size_t off = G7_VM_HEADER_SIZE;
    while (off < len) {
        /* Erased tail: 4 or more 0xff bytes mark the end of records. */
        if (off + G7_VM_HEADER_SIZE <= len &&
            buf[off] == 0xff && buf[off + 1] == 0xff &&
            buf[off + 2] == 0xff && buf[off + 3] == 0xff) {
            break;
        }
        int rc = vm_check_record(buf, len, off, 0, 0, 0, &off);
        if (rc < 0) {
            return rc;
        }
        count++;
    }
    return count;
}

int g7_store_vm_encode(uint8_t *out, size_t out_len, uint16_t id,
                       const uint8_t *payload, unsigned payload_len)
{
    if (out == 0 || id > 0x0fffu || payload_len > G7_VM_MAX_PAYLOAD) {
        return -1;
    }
    if (payload_len != 0 && payload == 0) {
        return -1;
    }
    size_t total = G7_VM_HEADER_SIZE + (size_t)payload_len;
    if (out_len < total) {
        return -1;
    }
    uint32_t v = (uint32_t)id | ((uint32_t)payload_len << 12);
    out[0] = g7_store_crc8(payload, payload_len);
    out[1] = (uint8_t)(v & 0xffu);
    out[2] = (uint8_t)((v >> 8) & 0xffu);
    out[3] = (uint8_t)((v >> 16) & 0xffu);
    for (unsigned i = 0; i < payload_len; i++) {
        out[G7_VM_HEADER_SIZE + i] = payload[i];
    }
    return (int)total;
}

int g7_store_vm_get(const uint8_t *buf, size_t len, unsigned index,
                    uint16_t *id, const uint8_t **payload,
                    unsigned *payload_len)
{
    if (buf == 0 || len < G7_VM_HEADER_SIZE) {
        return -1;
    }
    if (buf[0] != 0x55 || buf[1] != 0xaa || buf[2] != 0xaa || buf[3] != 0x55) {
        return -1;
    }
    size_t off = G7_VM_HEADER_SIZE;
    unsigned seen = 0;
    while (off < len) {
        if (off + G7_VM_HEADER_SIZE <= len &&
            buf[off] == 0xff && buf[off + 1] == 0xff &&
            buf[off + 2] == 0xff && buf[off + 3] == 0xff) {
            return 0;
        }
        uint16_t rid = 0;
        const uint8_t *rp = 0;
        unsigned rlen = 0;
        size_t next = 0;
        int rc = vm_check_record(buf, len, off, &rid, &rp, &rlen, &next);
        if (rc < 0) {
            return rc;
        }
        if (seen == index) {
            if (id != 0) {
                *id = rid;
            }
            if (payload != 0) {
                *payload = rp;
            }
            if (payload_len != 0) {
                *payload_len = rlen;
            }
            return 1;
        }
        seen++;
        off = next;
    }
    return 0;
}

int g7_store_vm_find(const uint8_t *buf, size_t len, uint16_t id,
                     const uint8_t **payload, unsigned *payload_len)
{
    int rc = g7_store_vm_validate(buf, len);
    if (rc < 0) {
        return rc;
    }
    int found = 0;
    for (int i = 0; i < rc; i++) {
        uint16_t rid = 0;
        const uint8_t *rp = 0;
        unsigned rlen = 0;
        int g = g7_store_vm_get(buf, len, (unsigned)i, &rid, &rp, &rlen);
        if (g != 1) {
            return g < 0 ? g : 0;
        }
        if (rid == id) {
            found = 1;
            if (payload != 0) {
                *payload = rp;
            }
            if (payload_len != 0) {
                *payload_len = rlen;
            }
        }
    }
    return found;
}

int g7_store_vm_append(uint8_t *buf, size_t len, uint16_t id,
                       const uint8_t *payload, unsigned payload_len)
{
    int count = g7_store_vm_validate(buf, len);
    if (count < 0) {
        return -1;
    }
    if (id > 0x0fffu || payload_len > G7_VM_MAX_PAYLOAD ||
        (payload_len != 0 && payload == 0)) {
        return -2;
    }
    /* Find the byte offset immediately after the last record. */
    size_t off = G7_VM_HEADER_SIZE;
    for (int i = 0; i < count; i++) {
        size_t next = 0;
        uint16_t rid = 0;
        const uint8_t *rp = 0;
        unsigned rlen = 0;
        int rc = vm_check_record(buf, len, off, &rid, &rp, &rlen, &next);
        if (rc < 0) {
            return -1;
        }
        off = next;
    }
    size_t total = G7_VM_HEADER_SIZE + (size_t)payload_len;
    if (off + total > len) {
        return -3;
    }
    int wrote = g7_store_vm_encode(buf + off, len - off, id, payload, payload_len);
    if (wrote < 0) {
        return -2;
    }
    return (int)off;
}

static int range_preserved(uint64_t off, uint64_t len)
{
    static const struct {
        uint32_t start;
        uint32_t end;
    } regions[] = {
        {0x00000u, 0x02000u},               /* UBOOT header copies 0 and 1 */
        {0x10000u, 0x11000u},               /* active JLFS header + uboot  */
        {G7_FLASH_SLOTB_DIR_OFFSET, G7_FLASH_SLOTB_DIR_OFFSET + G7_FLASH_SLOTB_DIR_SIZE},
        {G7_VM_OFFSET, G7_VM_OFFSET + G7_VM_SIZE},
        {G7_BTIF_OFFSET, G7_BTIF_OFFSET + G7_BTIF_SIZE},
        {G7_KEYMAC_OFFSET, G7_KEYMAC_OFFSET + G7_KEYMAC_SIZE},
    };
    if (len == 0 || off >= G7_FLASH_SIZE) {
        return 0;
    }
    uint64_t start = off;
    uint64_t end = off + len;
    if (end > G7_FLASH_SIZE) {
        end = G7_FLASH_SIZE;
    }
    for (unsigned i = 0; i < sizeof(regions) / sizeof(regions[0]); i++) {
        if (start < regions[i].end && end > regions[i].start) {
            return 1;
        }
    }
    return 0;
}

int g7_store_flash_preserved(uint32_t offset, uint32_t len)
{
    return range_preserved(offset, len);
}
