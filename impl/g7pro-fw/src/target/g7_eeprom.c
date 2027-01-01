/* 24C64 EEPROM access on the BR23 hardware I2C controller.
 *
 * Register sequence follows JieLi fw-AC63_BT_SDK cpu/br23/iic_hw.c
 * (Apache-2.0) and the bounded-wait pattern of c2-open-firmware's jl_iic.c:
 * every pending-flag spin has a finite limit, so an absent or wedged device
 * returns an error instead of hanging the caller.
 *
 * Writes: the ONLY write path is g7_eeprom_write_page(), hard-limited by
 * g7_ee_write_allowed() (g7_eemap.h) to 0x0C00..0x15FF and 0x1C00..0x1EFF
 * (config blob) plus 0x1F00..0x1FFF (records) - all erased in the stock
 * EEPROM; full backup
 * binaries/g7pro-official/backups/controller-eeprom-24c64-20261221.bin,
 * sha256 afc0314d...5f3d).  Stock data (profiles, sensor record 0x1840,
 * 0x1A00.. BT data) is never written.  Writes run only from task context
 * (app_core) and verify by read-back.
 *
 * Hardware I2C config recovered from stock controller v2.55 disassembly
 * (0x1e07ffa): port 'C' (IOMAP CON1 group 2 = PB4 SCL / PB6 SDA), 480 kHz,
 * high drive on, input filter off, pull-up off, master role.
 */
#include <stdint.h>
#include "g7_log.h"
#include "g7_eeprom.h"
#include "g7_eemap.h"
#include "g7_board.h"
#include "g7_lkrec.h"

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

/* JL_IIC register block (asm/br23.h JL_IIC_TypeDef at 0x1e2400).
 * Note: the SDK defines __u8/__u16/__u32 all as 32-bit `unsigned int`
 * ("special for struct") so every register occupies a 32-bit word:
 * CON0 +0, BUF +4, BAUD +8, CON1 +12. */
typedef struct {
    volatile u32 con0;
    volatile u32 buf;
    volatile u32 baud;
    volatile u32 con1;
} g7_iic_regs_t;

static g7_iic_regs_t *const g7_iic = (g7_iic_regs_t *)0x001E2400u;

/* I2C clock per device (notes/30): f = lsb / (2 (BAUD + 1)).  The SDK set
 * BAUD for G7_I2C_HZ at init; the register reads back 0, so keep shadows.
 * Only the IMU's may change (CDC `iic baud`); the EEPROM always keeps the
 * stock clock so no faster clock can ever reach a 24C64 write. */
extern int clk_get(const char *name);
static u32 g7_iic_baud_ee, g7_iic_baud_imu;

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
    g7_iic->con0 &= ~G7_IIC_CON0_DIR_IN;
    g7_iic->buf = byte;
    g7_iic->con0 |= G7_IIC_CON0_CFG_DONE;
    if (!g7_iic_wait()) {
        return 0;
    }
    /* SDK iic_send_is_ack(): !(CON0 & BIT(7)) -> bit clear means ACK. */
    return (g7_iic->con0 & G7_IIC_CON0_SEND_ACK) == 0u ? 1 : 0;
}

static int g7_iic_rx(u8 *byte, int ack)
{
    g7_iic->con0 |= G7_IIC_CON0_DIR_IN;
    if (ack) {
        g7_iic->con0 &= ~G7_IIC_CON0_RECV_NACK;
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

/* Bus lock: the console (g7_log task) and app_core both use the bus. */
extern void local_irq_disable(void);
extern void local_irq_enable(void);
extern void os_time_dly(int ticks);
static volatile u8 g7_iic_locked;
volatile u32 g7_iic_busy_rejects;

static int g7_iic_lock(void)
{
    int ok;
    local_irq_disable();
    ok = !g7_iic_locked;
    if (ok) {
        g7_iic_locked = 1;
    }
    local_irq_enable();
    if (!ok) {
        g7_iic_busy_rejects++;
    }
    return ok;
}

static void g7_iic_unlock(void)
{
    g7_iic_locked = 0;
}

static int g7_eeprom_read_locked(u16 addr, u8 *buf, u16 len)
{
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

int g7_eeprom_read(u16 addr, u8 *buf, u16 len)
{
    if (!buf || (u32)addr + (u32)len > G7_EEPROM_SIZE) {
        return -2;
    }
    if (g7_eeprom_present == 0u) {
        return -1;
    }
    if (!g7_iic_lock()) {
        return -4;
    }
    int rc = g7_eeprom_read_locked(addr, buf, len);
    g7_iic_unlock();
    return rc;
}

volatile u32 g7_eeprom_writes, g7_eeprom_write_errs, g7_eeprom_write_refused;
volatile u32 g7_eeprom_write_last;

/* Page write inside our allowed areas only (g7_eemap.h).  rc: 0 ok, -1 absent,
 * -2 refused (range/page/args), -3 bus error, -4 busy, -5 write-cycle
 * timeout, -6 read-back mismatch.  Task context only (sleeps). */
int g7_eeprom_write_page(u16 addr, const u8 *buf, u16 len)
{
    /* Allowed areas: include/g7_eemap.h (all 0xFF in the stock backup). */
    if (!buf || !g7_ee_write_allowed(addr, len)) {
        g7_eeprom_write_refused++;
        return -2;
    }
    if (g7_eeprom_present == 0u) {
        return -1;
    }
    if (!g7_iic_lock()) {
        return -4;
    }
    g7_eeprom_write_last = addr;
    hw_iic_start(0);
    int ok = g7_iic_tx((u8)(G7_EEPROM_ADDR & 0xFEu)) &&
             g7_iic_tx((u8)(addr >> 8)) &&
             g7_iic_tx((u8)(addr & 0xFFu));
    for (u16 i = 0; ok && i < len; i++) {
        ok = g7_iic_tx(buf[i]);
    }
    hw_iic_stop(0);
    int rc = 0;
    if (!ok) {
        rc = -3;
    } else {
        /* ACK polling: the 24C64 NACKs its address during the (<=5 ms)
         * internal write cycle.  Address-only probes do not program. */
        int done = 0;
        for (int t = 0; t < 10 && !done; t++) {
            os_time_dly(1);
            done = g7_iic_probe(G7_EEPROM_ADDR);
        }
        if (!done) {
            rc = -5;
        } else {
            u8 rb[32];
            if (g7_eeprom_read_locked(addr, rb, len) != 0) {
                rc = -3;
            } else {
                for (u16 i = 0; i < len; i++) {
                    if (rb[i] != buf[i]) {
                        rc = -6;
                        break;
                    }
                }
            }
        }
    }
    g7_iic_unlock();
    if (rc == 0) {
        g7_eeprom_writes++;
    } else {
        g7_eeprom_write_errs++;
    }
    return rc;
}

/* ---- IMU register access on the same bus (notes/19) ----------------------
 * 8-bit register address.  Refuses the EEPROM address so this path can never
 * write the 24C64; only the IMU candidates of stock table 0x1e0a06e. */
/* Bus locked, idle: IMU clock on (1) or back to the EEPROM/stock clock (0). */
static void g7_iic_imu_clock(int imu)
{
    if (g7_iic_baud_imu != g7_iic_baud_ee && g7_iic_baud_ee != 0u) {
        g7_iic->baud = imu ? g7_iic_baud_imu : g7_iic_baud_ee;
    }
}

/* CDC `iic baud [n]`: IMU I2C BAUD (f = lsb / (2 (n + 1)); 11 = 1 MHz, the
 * LSM6DSV16B maximum, is the fastest accepted). */
void g7_iic_baud_console(const char *a)
{
    while (*a == ' ') {
        a++;
    }
    if (*a >= '0' && *a <= '9') {
        u32 n = 0;
        for (; *a >= '0' && *a <= '9'; a++) {
            n = n * 10u + (u32)(*a - '0');
        }
        u32 lsb = (u32)clk_get("lsb");
        u32 min = lsb / (2u * 1000000u) - 1u;
        if (n < min) {
            n = min;
        }
        g7_iic_baud_imu = n;
    }
    u32 lsb = (u32)clk_get("lsb");
    g7_log("iic: baud imu %u (%u Hz) eeprom %u (%u Hz), lsb %u", (unsigned)g7_iic_baud_imu,
           (unsigned)(lsb / (2u * (g7_iic_baud_imu + 1u))), (unsigned)g7_iic_baud_ee,
           (unsigned)(lsb / (2u * (g7_iic_baud_ee + 1u))), (unsigned)lsb);
}

static int g7_imu_addr_ok(u8 dev)
{
    dev &= 0xFEu;
    return dev == 0xD4u || dev == 0xD6u || dev == 0xD2u || dev == 0xD0u;
}

int g7_imu_read(u8 dev, u8 reg, u8 *buf, u16 len)
{
    if (!buf || !len || len > 64u || !g7_imu_addr_ok(dev)) {
        return -2;
    }
    if (!g7_iic_lock()) {
        return -4;
    }
    g7_iic_imu_clock(1);
    hw_iic_start(0);
    int ok = g7_iic_tx((u8)(dev & 0xFEu)) && g7_iic_tx(reg);
    if (ok) {
        hw_iic_start(0);
        ok = g7_iic_tx((u8)((dev & 0xFEu) | 1u));
        for (u16 i = 0; ok && i < len; i++) {
            ok = g7_iic_rx(&buf[i], i + 1u < len);
        }
    }
    hw_iic_stop(0);
    g7_iic_imu_clock(0);
    g7_iic_unlock();
    return ok ? 0 : -3;
}

int g7_imu_write(u8 dev, u8 reg, u8 val)
{
    if (!g7_imu_addr_ok(dev)) {
        return -2;
    }
    if (!g7_iic_lock()) {
        return -4;
    }
    g7_iic_imu_clock(1);
    hw_iic_start(0);
    int ok = g7_iic_tx((u8)(dev & 0xFEu)) && g7_iic_tx(reg) && g7_iic_tx(val);
    hw_iic_stop(0);
    g7_iic_imu_clock(0);
    g7_iic_unlock();
    return ok ? 0 : -3;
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

/* Live I2C diagnosis: log clock/registers and run one raw byte transaction
 * with an explicit iteration count, both with IE=0 and IE=1. */
extern int clk_get(const char *name);
extern void delay(unsigned int count);

void g7_iic_diag(void)
{
    volatile u32 *iic = (volatile u32 *)0x001E2400u;
    const volatile u32 *iomap = (const volatile u32 *)0x001E5118u;
    volatile u32 *portb = (volatile u32 *)0x001E5040u;

    g7_log("iic: clk_lsb=%d con0=%08x buf=%08x baud=%08x con1=%08x",
           clk_get("lsb"), (unsigned)iic[0], (unsigned)iic[1],
           (unsigned)iic[2], (unsigned)iic[3]);
    g7_log("iic: iomap0=%08x iomap1=%08x",
           (unsigned)iomap[0], (unsigned)iomap[1]);
    g7_log("iic: pb out=%08x in=%08x dir=%08x die=%08x",
           (unsigned)portb[0], (unsigned)portb[1], (unsigned)portb[2],
           (unsigned)portb[3]);
    g7_log("iic: pb pu=%08x pd=%08x hd0=%08x hd=%08x",
           (unsigned)portb[4], (unsigned)portb[5],
           (unsigned)portb[6], (unsigned)portb[7]);
    g7_log("iic: status=%u present=%u timeouts=%u",
           (unsigned)g7_eeprom_status, (unsigned)g7_eeprom_present,
           (unsigned)g7_iic_timeouts);

    /* Bus idle check with internal pull-ups temporarily forced on. */
    u32 old_pu = portb[4];
    portb[4] = old_pu | 0x10u | 0x40u;
    delay(20);
    g7_log("iic: pb.in pu_forced=%08x", (unsigned)portb[1]);
    portb[4] = old_pu;

    /* Raw address probe (START, 0xA0, STOP) with IE=0 then IE=1. */
    for (int ie = 0; ie < 2; ie++) {
        if (ie) {
            iic[0] &= ~0x100u;
            iic[0] |= 0x100u;
        } else {
            iic[0] &= ~0x100u;
        }
        u32 before = iic[0];
        iic[0] = (iic[0] | 0x20u) & ~0x08u; /* preset restart, dir out */
        iic[1] = 0xA0u;
        iic[0] |= 0x04u;                    /* cfg_done */
        u32 n;
        for (n = 0; n < 500000u; n++) {
            if (iic[0] & 0x8000u) {
                break;
            }
        }
        u32 hit0 = iic[0];
        if (hit0 & 0x8000u) {
            iic[0] |= 0x4000u;
        }
        g7_log("iic: raw ie=%d before=%08x n=%u after=%08x clr=%08x",
               ie, (unsigned)before, (unsigned)n, (unsigned)hit0,
               (unsigned)iic[0]);
        hw_iic_stop(0);
        g7_log("iic: stop con0=%08x con1=%08x", (unsigned)iic[0],
               (unsigned)iic[3]);
        /* Re-enable controller after stop/preset-end experiment. */
        iic[0] &= ~0x100u;
        if (!(iic[0] & 1u)) {
            iic[0] |= 1u;
        }
    }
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
    g7_iic_baud_ee = (u32)clk_get("lsb") / (2u * G7_I2C_HZ) - 1u;   /* = hw_iic_set_baud */
    if (g7_iic_baud_imu == 0u) {
        g7_iic_baud_imu = (u32)clk_get("lsb") / (2u * G7_I2C_IMU_HZ) - 1u;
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
