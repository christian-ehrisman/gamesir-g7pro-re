/* Read-only 24C64 EEPROM access on the BR23 hardware I2C controller.
 *
 * Register sequence follows JieLi fw-AC63_BT_SDK cpu/br23/iic_hw.c
 * (Apache-2.0) and the bounded-wait pattern of c2-open-firmware's jl_iic.c:
 * every pending-flag spin has a finite limit, so an absent or wedged device
 * returns an error instead of hanging the caller.  This module contains no
 * write path (stock pins PB4/PB6 are shared by EEPROM, IMU and SCC, and we
 * must not modify any of them before the full backup and inventory exist).
 *
 * Hardware I2C config recovered from stock controller v2.55 disassembly
 * (0x1e07ffa): port 'C' (IOMAP CON1 group 2 = PB4 SCL / PB6 SDA), 480 kHz,
 * high drive on, input filter off, pull-up off, master role.
 */
#include <stdint.h>
#include "g7_eeprom.h"
#include "g7_board.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* SDK unit cpu/br23/iic_hw.c (fw-AC63_BT_SDK, Apache-2.0). */
int hw_iic_init(const int iic);
void hw_iic_start(const int iic);
void hw_iic_stop(const int iic);

/* ABI-compatible copy of SDK struct hw_iic_config (asm/iic_hw.h); iic_hw.c
 * reads this table through its own declaration. */
struct g7_hw_iic_config {
    u8 port;
    u32 baudrate;
    u8 hdrive;
    u8 io_filter;
    u8 io_pu;
    u8 role;
};

const struct g7_hw_iic_config hw_iic_cfg[] = {
    {
        .port      = 'C',
        .baudrate  = G7_I2C_HZ,
        .hdrive    = 1u,
        .io_filter = 0u,
        .io_pu     = 0u,
        .role      = 0u, /* IIC_MASTER */
    },
};

/* JL_IIC register block (asm/br23.h JL_IIC_TypeDef at 0x1e2400). */
typedef struct {
    volatile u16 con0;
    volatile u8  buf;
    volatile u8  baud;
    volatile u16 con1;
} g7_iic_regs_t;

static g7_iic_regs_t *const g7_iic = (g7_iic_regs_t *)0x001E2400u;

#define G7_IIC_CON0_ENABLE     (1u << 0)
#define G7_IIC_CON0_CFG_DONE   (1u << 2)
#define G7_IIC_CON0_DIR_IN     (1u << 3)
#define G7_IIC_CON0_RECV_NACK  (1u << 6)
#define G7_IIC_CON0_SEND_ACK   (1u << 7)
#define G7_IIC_CON0_PND        (1u << 15)
#define G7_IIC_CON0_PND_CLR    (1u << 14)

#define G7_IIC_SPIN            20000u
#define G7_EEPROM_CHUNK        32u

volatile u32 g7_eeprom_status;
volatile u32 g7_eeprom_init_rc;
volatile u32 g7_eeprom_present;
volatile u32 g7_eeprom_sensor_ok;
volatile u32 g7_eeprom_sensor_word;
volatile u32 g7_eeprom_sensor_sentinel;
__attribute__((used)) volatile u32 g7_eeprom_dump_ok;
__attribute__((used)) volatile u32 g7_eeprom_dump_len;
volatile u32 g7_iic_timeouts;
u8 g7_eeprom_sensor[G7_EEPROM_SENSOR_LEN];
u8 g7_eeprom_dump_buf[G7_EEPROM_SIZE];

static int g7_iic_wait(void)
{
    for (u32 n = 0; n < G7_IIC_SPIN; n++) {
        if (g7_iic->con0 & G7_IIC_CON0_PND) {
            g7_iic->con0 |= G7_IIC_CON0_PND_CLR;
            return 1;
        }
    }
    g7_iic_timeouts++;
    return 0;
}

static int g7_iic_tx(u8 byte)
{
    g7_iic->con0 &= (u16)~G7_IIC_CON0_DIR_IN;
    g7_iic->buf = byte;
    g7_iic->con0 |= G7_IIC_CON0_CFG_DONE;
    if (!g7_iic_wait()) {
        return 0;
    }
    return (g7_iic->con0 & G7_IIC_CON0_SEND_ACK) != 0u ? 1 : 0;
}

static int g7_iic_rx(u8 *byte, int ack)
{
    g7_iic->con0 |= G7_IIC_CON0_DIR_IN;
    if (ack) {
        g7_iic->con0 &= (u16)~G7_IIC_CON0_RECV_NACK;
    } else {
        g7_iic->con0 |= G7_IIC_CON0_RECV_NACK;
    }
    g7_iic->buf = 0xFFu;
    g7_iic->con0 |= G7_IIC_CON0_CFG_DONE;
    if (!g7_iic_wait()) {
        return 0;
    }
    *byte = g7_iic->buf;
    return 1;
}

/* Quick write: START, address byte, STOP.  No data byte is sent (the 24C64
 * only latches/commits on STOP of a data write, so this is a pure probe). */
static int g7_iic_probe(u8 addr)
{
    hw_iic_start(0);
    int ok = g7_iic_tx((u8)(addr & 0xFEu));
    hw_iic_stop(0);
    return ok;
}

/* Random read with a 2-byte address (24C64): START, W addr, addr hi, addr
 * lo, repeated START, R addr, len bytes (last NACKed), STOP. */
static int g7_iic_read16(u8 addr, u16 reg, u8 *buf, int len)
{
    hw_iic_start(0);
    int ok = g7_iic_tx((u8)(addr & 0xFEu)) &&
             g7_iic_tx((u8)(reg >> 8)) &&
             g7_iic_tx((u8)(reg & 0xFFu));
    if (ok) {
        hw_iic_start(0);
        ok = g7_iic_tx((u8)((addr & 0xFEu) | 1u));
        for (int i = 0; ok && i < len; i++) {
            ok = g7_iic_rx(&buf[i], i < len - 1);
        }
    }
    hw_iic_stop(0);
    return ok;
}

int g7_eeprom_read(u16 addr, u8 *buf, u16 len)
{
    if (!buf || (u32)addr + (u32)len > G7_EEPROM_SIZE) {
        return -2;
    }
    if (g7_eeprom_present == 0u) {
        return -1;
    }
    while (len) {
        u16 n = len < G7_EEPROM_CHUNK ? len : G7_EEPROM_CHUNK;
        if (!g7_iic_read16(G7_EEPROM_ADDR, addr, buf, n)) {
            return -3;
        }
        addr = (u16)(addr + n);
        buf += n;
        len = (u16)(len - n);
    }
    return 0;
}

int g7_eeprom_dump_all(void)
{
    g7_eeprom_dump_len = 0u;
    g7_eeprom_dump_ok = 0u;
    int rc = g7_eeprom_read(0u, g7_eeprom_dump_buf, G7_EEPROM_SIZE);
    if (rc == 0) {
        g7_eeprom_dump_len = G7_EEPROM_SIZE;
        g7_eeprom_dump_ok = 1u;
    }
    return rc;
}

void g7_eeprom_boot_read(void)
{
    g7_eeprom_status = G7_EEPROM_STATUS_UNINIT;
    g7_eeprom_present = 0u;
    g7_eeprom_sensor_ok = 0u;
    g7_eeprom_sensor_word = 0u;
    g7_eeprom_sensor_sentinel = 0u;
    for (u32 i = 0; i < G7_EEPROM_SENSOR_LEN; i++) {
        g7_eeprom_sensor[i] = 0u;
    }

    g7_eeprom_init_rc = (u32)(uintptr_t)hw_iic_init(0);
    if (g7_eeprom_init_rc != 0u) {
        g7_eeprom_status = G7_EEPROM_STATUS_INIT_ERR;
        return;
    }

    if (!g7_iic_probe(G7_EEPROM_ADDR)) {
        g7_eeprom_status = G7_EEPROM_STATUS_ABSENT;
        return;
    }
    g7_eeprom_present = 1u;

    int rc = g7_eeprom_read(G7_EEPROM_SENSOR_ADDR, g7_eeprom_sensor,
                            G7_EEPROM_SENSOR_LEN);
    if (rc != 0) {
        g7_eeprom_status = G7_EEPROM_STATUS_READ_ERR;
        return;
    }
    g7_eeprom_sensor_ok = 1u;
    g7_eeprom_sensor_word = (u32)g7_eeprom_sensor[0] |
                            ((u32)g7_eeprom_sensor[1] << 8) |
                            ((u32)g7_eeprom_sensor[2] << 16);
    if (g7_eeprom_sensor[1] == 0x6Au && g7_eeprom_sensor[2] == 0xA6u) {
        g7_eeprom_sensor_sentinel = 1u;
    }
    g7_eeprom_status = G7_EEPROM_STATUS_OK;
}
