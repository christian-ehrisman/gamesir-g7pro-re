/* IMU bring-up on the shared I2C bus (PB4/PB6).  Stock probe table 0x1e0a06e
 * lists 13 chips at 8-bit addresses 0xD0/0xD2/0xD4/0xD6; the EEPROM sensor
 * record 0x1840 names the populated one.  Step 1: identify it (notes/19). */
#include <stdint.h>
#include "g7_imu_target.h"
#include "g7_eeprom.h"
#include "g7_log.h"
#include "g7_gyro.h"

static const char *skip(const char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

static const char *hexnum(const char *s, unsigned *v)
{
    unsigned x = 0;
    int n = 0;
    s = skip(s);
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    for (;; s++, n++) {
        char c = *s;
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else break;
        x = x * 16u + d;
    }
    *v = x;
    return n ? s : (const char *)0;
}

static void imu_who(void)
{
    static const uint8_t devs[4] = { 0xD4u, 0xD6u, 0xD2u, 0xD0u };
    /* WHO_AM_I candidates: 0x00 QMI8658/BMI, 0x0F ST LSM6*, 0x75 ICM-426xx. */
    static const uint8_t regs[3] = { 0x00u, 0x0Fu, 0x75u };
    g7_log("imu: sensor rec %02x %02x %02x", (unsigned)g7_eeprom_sensor[0],
           (unsigned)g7_eeprom_sensor[1], (unsigned)g7_eeprom_sensor[2]);
    for (int d = 0; d < 4; d++) {
        int rc[3];
        uint8_t v[3] = { 0, 0, 0 };
        for (int r = 0; r < 3; r++) {
            rc[r] = g7_imu_read(devs[d], regs[r], &v[r], 1u);
        }
        g7_log("imu: dev %02x r00=%d/%02x r0f=%d/%02x r75=%d/%02x",
               (unsigned)devs[d], rc[0], (unsigned)v[0], rc[1], (unsigned)v[1],
               rc[2], (unsigned)v[2]);
    }
}

/* Stock init for sensor id 2 (WHO_AM_I 0x71, LSM6DSV16B-class), copied from
 * v2.55 0x1e0a394..0x1e0a53c: CTRL3 BOOT; CTRL3 |= SW_RESET; CTRL3 |= BDU;
 * CTRL4 = 0x02; CTRL2 = 0x08 (gyro 960 Hz HP); CTRL6 = 0x04 (+-2000 dps);
 * CTRL1 = 0x08 (accel 960 Hz HP); CTRL8 = 0x01 (+-4 g). */
#define IMU_DEV 0xD6u
extern void os_time_dly(int ticks);
volatile uint8_t g7_imu_ready;

static int wr(uint8_t reg, uint8_t v)
{
    return g7_imu_write(IMU_DEV, reg, v);
}

static int rmw_set(uint8_t reg, uint8_t bits)
{
    uint8_t v;
    int rc = g7_imu_read(IMU_DEV, reg, &v, 1u);
    return rc ? rc : wr(reg, (uint8_t)(v | bits));
}

int g7_imu_init(void)
{
    uint8_t who = 0;
    g7_imu_ready = 0;
    int rc = g7_imu_read(IMU_DEV, 0x0Fu, &who, 1u);
    if (rc || who != 0x71u) {
        return rc ? rc : -10;
    }
    if ((rc = wr(0x12u, 0x80u)) != 0) return rc;
    os_time_dly(1);
    if ((rc = rmw_set(0x12u, 0x01u)) != 0) return rc;
    os_time_dly(1);
    if ((rc = rmw_set(0x12u, 0x40u)) != 0) return rc;
    if ((rc = wr(0x13u, 0x02u)) != 0) return rc;
    if ((rc = wr(0x11u, 0x08u)) != 0) return rc;
    if ((rc = wr(0x15u, 0x04u)) != 0) return rc;
    if ((rc = wr(0x10u, 0x08u)) != 0) return rc;
    if ((rc = wr(0x17u, 0x01u)) != 0) return rc;
    g7_imu_ready = 1;
    return 0;
}

/* Power-off: gyro and accelerometer to power-down (CTRL2/CTRL1 ODR 0) so
 * the IMU does not keep drawing from the battery while the MCU is off. */
int g7_imu_sleep(void)
{
    g7_imu_ready = 0;
    int rc = wr(0x11u, 0x00u);
    int rc2 = wr(0x10u, 0x00u);
    return rc ? rc : rc2;
}

/* Gyro x,y,z then accel x,y,z (raw LSB).  0 ok. */
int g7_imu_sample(int16_t out[6])
{
    uint8_t b[12];
    int rc = g7_imu_read(IMU_DEV, 0x22u, b, 12u);
    if (rc) {
        return rc;
    }
    for (int i = 0; i < 6; i++) {
        out[i] = (int16_t)((uint16_t)b[2 * i] | ((uint16_t)b[2 * i + 1] << 8));
    }
    return 0;
}

static volatile unsigned g_stream, g_mon, g_rec;
static uint32_t g_rec_seq;

/* ---- app_core side: init after guard-stable, one sample per tick -------- */
static g7_gyro_t g_gyro;
static int16_t g_raw[6];
static uint8_t g_new, g_tries;
static uint32_t g_last_ms, g_next_try, g_dt;
static volatile uint8_t g_zero_req;
static int8_t g_zero_said;
static int8_t g_factory;     /* 1 seeded, 0 no record, -1 implausible, -2 read error */
volatile uint32_t g7_imu_errs, g7_imu_samples, g7_gyro_counts, g7_gyro_ticks_on;
extern volatile uint32_t g7_mouse_reports;

void g7_imu_tick(uint32_t now)
{
    if (!g7_imu_ready) {
        /* up to 3 attempts, 5 s apart (absent chip / emulator: no bus spin) */
        if (g_tries >= 3u || (g_tries && (int32_t)(now - g_next_try) < 0)) {
            return;
        }
        g_tries++;
        g_next_try = now + 5000u;
        int rc = g7_imu_init();
        g7_log("imu: init rc=%d (try %u)", rc, (unsigned)g_tries);
        if (rc) {
            return;
        }
        g7_gyro_init(&g_gyro);
        {
            /* stock factory calibration, EEPROM 0x1820 - READ ONLY (stock
             * data, never written by us; notes/20 §3) */
            uint8_t rec[G7_IMU_FACTORY_LEN];
            int rrc = g7_eeprom_read(G7_IMU_FACTORY_ADDR, rec, G7_IMU_FACTORY_LEN);
            g_factory = rrc ? -2 : (int8_t)g7_gyro_seed_factory(&g_gyro, rec);
            g7_log("imu: factory cal rc=%d src=%d gyro=%d %d %d acc_off=%d %d %d",
                   rrc, (int)g_factory, (int)(g_gyro.bias[0] / 16), (int)(g_gyro.bias[1] / 16),
                   (int)(g_gyro.bias[2] / 16), (int)g_gyro.acc_off[0], (int)g_gyro.acc_off[1],
                   (int)g_gyro.acc_off[2]);
        }
        g_last_ms = now;
    }
    if (g7_imu_sample(g_raw) != 0) {
        g7_imu_errs++;
        return;
    }
    g7_imu_samples++;
    g_dt = now - g_last_ms;
    g_last_ms = now;
    g_new = 1;
}

/* app_core, after the remap engine (cfg may be NULL: bias tracking only). */
void g7_imu_apply(const g7_gyro_cfg_t *cfg, const g7_input_t *in, uint8_t layer, uint8_t req,
                  g7_output_t *out)
{
    static const g7_gyro_cfg_t off = { G7_GYRO_OFF, 0, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (!g_new) {
        return;
    }
    g_new = 0;
    if (g_zero_req) {
        g_zero_req = 0;
        g_zero_said = 0;
        g7_gyro_zero(&g_gyro, 300u);
        g7_log("imu: zeroing bias, keep still 3 s");
    }
    g7_output_t dummy;
    int16_t bx = out->mouse_dx, by = out->mouse_dy;
    g7_gyro_tick(&g_gyro, cfg ? cfg : &off, g_raw, g_dt, in, layer, req, cfg ? out : &dummy);
    if (g_gyro.active) {
        g7_gyro_ticks_on++;
        int32_t d = (int32_t)out->mouse_dx - bx, e = (int32_t)out->mouse_dy - by;
        g7_gyro_counts += (uint32_t)(d < 0 ? -d : d) + (uint32_t)(e < 0 ? -e : e);
    }
    if (g_rec) {
        /* `imu rec N`: every tick, for offline replay (notes/19) */
        g_rec--;
        g7_log("R %u %u %d %d %d %d %d %d %d %d %u", (unsigned)g_rec_seq++, (unsigned)g_dt,
               g_raw[0], g_raw[1], g_raw[2], g_raw[3], g_raw[4], g_raw[5],
               cfg ? (int)out->mouse_dx - bx : 0, cfg ? (int)out->mouse_dy - by : 0,
               (unsigned)g_gyro.active);
    }
    if (g_gyro.zero_result != g_zero_said) {
        g_zero_said = g_gyro.zero_result;
        if (g_zero_said > 0) {
            g7_log("imu: zero ok bias=%d %d %d (1/16 LSB)", (int)g_gyro.bias[0],
                   (int)g_gyro.bias[1], (int)g_gyro.bias[2]);
        } else if (g_zero_said < 0) {
            g7_log("imu: zero FAILED (moved), bias kept");
        }
    }
}

/* Called every log-task tick (~10 ms): one sample per 5 ticks while a stream
 * is pending, so the console stays responsive and the log keeps draining. */
void g7_imu_poll(void)
{
    static unsigned div, mdiv;
    if (g_mon && ++mdiv >= 5u) {
        mdiv = 0;
        g_mon--;
        g7_log("gyro: %d %d %d act=%u b=%u", (int)(g_gyro.yaw_mdps / 100),
               (int)(g_gyro.pitch_mdps / 100), (int)(g_gyro.roll_mdps / 100),
               (unsigned)g_gyro.active, (unsigned)g_gyro.bias_valid);
    }
    if (!g_stream || ++div < 5u) {
        return;
    }
    div = 0;
    g_stream--;
    int16_t v[6];
    int rc = g7_imu_sample(v);
    g7_log("imu: g %d %d %d a %d %d %d rc=%d", v[0], v[1], v[2], v[3], v[4],
           v[5], rc);
}

void g7_imu_console(const char *a)
{
    a = skip(a);
    if (a[0] == 'i' && a[1] == 'n' && a[2] == 'i' && a[3] == 't') {
        g7_log("imu: init rc=%d", g7_imu_init());
        return;
    }
    if (a[0] == 'z' && a[1] == 'e') {
        g_zero_req = 1;
        g7_log("imu: zero queued");
        return;
    }
    if (a[0] == 'm' && a[1] == 'o') {
        unsigned n = 0;
        for (const char *q = skip(a + 3); *q >= '0' && *q <= '9'; q++) {
            n = n * 10u + (unsigned)(*q - '0');
        }
        g_mon = n ? (n > 72000u ? 72000u : n) : 200u;   /* 20 Hz lines */
        return;
    }
    if (a[0] == '?' || (a[0] == 's' && a[1] == 't' && a[2] == 'a')) {
        g7_log("imu: on_ticks=%u counts=%u mouse_rpts=%u dt=%u", (unsigned)g7_gyro_ticks_on,
               (unsigned)g7_gyro_counts, (unsigned)g7_mouse_reports, (unsigned)g_dt);
        g7_log("imu: ready=%u tries=%u samples=%u errs=%u bias_ok=%u src=%u bias=%d %d %d act=%u factory=%d",
               (unsigned)g7_imu_ready, (unsigned)g_tries, (unsigned)g7_imu_samples,
               (unsigned)g7_imu_errs, (unsigned)g_gyro.bias_valid, (unsigned)g_gyro.bias_src,
               (int)g_gyro.bias[0], (int)g_gyro.bias[1], (int)g_gyro.bias[2],
               (unsigned)g_gyro.active, (int)g_factory);
        return;
    }
    if (a[0] == 's' && a[1] == 't') {
        g_stream = 0;
        g_mon = 0;
        g_rec = 0;
        g7_log("imu: stream stopped");
        return;
    }
    if (a[0] == 'r' && a[1] == 'e' && a[2] == 'c') {
        unsigned n = 0;
        for (const char *q = skip(a + 3); *q >= '0' && *q <= '9'; q++) {
            n = n * 10u + (unsigned)(*q - '0');
        }
        g_rec_seq = 0;
        g_rec = n ? (n > 6000u ? 6000u : n) : 1000u;   /* ticks (10 ms) */
        g7_log("imu: recording %u ticks", (unsigned)g_rec);
        return;
    }
    if (a[0] == 'r' && a[1] == 'd') {
        unsigned n = 0;
        for (const char *q = skip(a + 2); *q >= '0' && *q <= '9'; q++) {
            n = n * 10u + (unsigned)(*q - '0');
        }
        if (n == 0u || n > 2400u) {
            n = 10;     /* decimal count, 20 Hz: 2400 = 2 min */
        }
        g_stream = n;   /* sent by g7_imu_poll() from the log task loop */
        return;
    }
    if (*a == '\0' || (a[0] == 'w' && a[1] == 'h' && a[2] == 'o')) {
        imu_who();
        return;
    }
    if ((a[0] == 'r' || a[0] == 'w') && a[1] == ' ') {
        unsigned dev, reg, val = 1;
        const char *p = hexnum(a + 2, &dev);
        if (p) {
            p = hexnum(p, &reg);
        }
        if (p) {
            const char *q = hexnum(p, &val);
            if (!q && a[0] == 'w') {
                p = 0;
            }
        }
        if (!p || dev > 0xFFu || reg > 0xFFu) {
            g7_log("imu: usage: imu who|init|rd [n]|rec [ticks]|r dev reg [n]|w dev reg val");
            return;
        }
        if (a[0] == 'w') {
            int rc = g7_imu_write((uint8_t)dev, (uint8_t)reg, (uint8_t)val);
            g7_log("imu: w %02x %02x=%02x rc=%d", dev, reg, val, rc);
            return;
        }
        uint8_t buf[16];
        if (val == 0u || val > 16u) {
            val = 16u;
        }
        int rc = g7_imu_read((uint8_t)dev, (uint8_t)reg, buf, (uint16_t)val);
        if (rc) {
            g7_log("imu: r %02x %02x rc=%d", dev, reg, rc);
            return;
        }
        char line[56];
        static const char hx[] = "0123456789abcdef";
        unsigned k = 0;
        for (unsigned i = 0; i < val; i++) {
            line[k++] = hx[buf[i] >> 4];
            line[k++] = hx[buf[i] & 15u];
            line[k++] = ' ';
        }
        line[k ? k - 1 : 0] = '\0';
        g7_log("imu: r %02x %02x: %s", dev, reg, line);
        return;
    }
    g7_log("imu: usage: imu who | r <dev> <reg> [n] | w <dev> <reg> <val>");
}
