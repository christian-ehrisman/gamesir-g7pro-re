/* IMU bring-up on the shared I2C bus (PB4/PB6).  Stock probe table 0x1e0a06e
 * lists 13 chips at 8-bit addresses 0xD0/0xD2/0xD4/0xD6; the EEPROM sensor
 * record 0x1840 names the populated one.  Step 1: identify it (notes/19). */
#include <stdint.h>
#include "g7_imu_target.h"
#include "g7_eeprom.h"
#include "g7_log.h"
#include "g7_gyro.h"

extern unsigned long jiffies_msec(void);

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
 * CTRL4 = 0x02; CTRL2 = 0x08 (gyro 480 Hz HP); CTRL6 = 0x04 (+-2000 dps);
 * CTRL1 = 0x08 (accel 480 Hz HP); CTRL8 = 0x01 (+-4 g).  ODR code 8 is 480 Hz
 * (ST lsm6dsv16b_reg.h; 9 = 960): measured 476 FIFO samples/s = 480 Hz x
 * FREQ_FINE -4 (2027-01-01, notes/30). */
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

/* ---- Gyro FIFO (notes/30) -------------------------------------------------
 * The gyro runs at 480 Hz inside the chip; one instantaneous sample per loop
 * pass, multiplied by the pass time, aliases and loses rotation whenever a
 * pass runs late.  With the FIFO on, the gyro is batched in the chip and each
 * pass drains every sample since the last one; their mean rate over their
 * exact span (count x sample period) goes to the gyro engine, so the integral
 * is exact however the passes jitter.  Accel is read as before from 0x28
 * (Z, Y, X order on this chip; the engine's axis signs were fitted to it).
 * Registers per ST lsm6dsv16b_reg.h (WHO_AM_I 0x71). */
#define IMU_FIFO_CTRL3    0x09u   /* BDR_GY [7:4], BDR_XL [3:0] (0 = not batched) */
#define IMU_FIFO_CTRL4    0x0Au   /* FIFO_MODE [2:0]: 0 bypass (empties), 6 continuous */
#define IMU_FIFO_STATUS1  0x1Bu   /* DIFF_FIFO [7:0]; STATUS2 bit0 DIFF_FIFO[8], bit6 OVR */
#define IMU_FIFO_TAG      0x78u   /* words of 7 B: tag (sensor [7:3]), x, y, z */
#define IMU_INTERNAL_FREQ 0x4Fu   /* FREQ_FINE: ODR = nominal x (1 + 0.0013 x FREQ_FINE) */
#define IMU_OUT_A         0x28u
#define IMU_TAG_GY        0x01u
#define IMU_FIFO_STALL_MS 50u     /* more than this in the FIFO = a stall: flush */

static uint16_t g_fifo_hz = 480u; /* 0 off, 240/480 = gyro ODR (CDC `imu fifo`) */
static volatile uint16_t g_fifo_req;
static volatile uint8_t g_fifo_apply;
static uint8_t g_fifo_chunk = 9u; /* words per I2C read: 9 x 7 = 63 B; 1 = no rollover */
static uint32_t g_fifo_sample_ns = 2083333u;   /* 1 / 480 Hz, trimmed by FREQ_FINE */
static uint32_t g_fifo_t0;        /* jiffies at (re)start, for the measured rate */
static int8_t g_freq_fine;
static uint32_t g_dt_us;
volatile uint32_t g7_imu_fifo_words, g7_imu_fifo_passes, g7_imu_fifo_empty,
    g7_imu_fifo_flush, g7_imu_fifo_max, g7_imu_fifo_other, g7_imu_fifo_ovr;

/* Batch rate codes (BDR_GY: 7 = 240 Hz, 8 = 480 Hz).  Never above the gyro
 * ODR (480 Hz): the FIFO would then still only get 480 samples/s while the
 * span math assumed more (mouse at half speed). */
static uint8_t imu_bdr_code(unsigned hz)
{
    return hz >= 480u ? 8u : hz >= 240u ? 7u : 0u;
}

/* Bypass empties the FIFO; then gyro batching at g_fifo_hz in continuous
 * mode (or everything off). */
static int imu_fifo_config(void)
{
    int rc = wr(IMU_FIFO_CTRL4, 0x00u);
    if (rc) {
        return rc;
    }
    uint8_t code = imu_bdr_code(g_fifo_hz);
    if ((rc = wr(IMU_FIFO_CTRL3, (uint8_t)(code << 4))) != 0) {
        return rc;
    }
    return code ? wr(IMU_FIFO_CTRL4, 0x06u) : 0;
}

/* Sample period of the batched gyro from FREQ_FINE (per-chip trim). */
static void imu_fifo_period(void)
{
    uint8_t f = 0;
    if (g7_imu_read(IMU_DEV, IMU_INTERNAL_FREQ, &f, 1u) == 0) {
        g_freq_fine = (int8_t)f;
    }
    int32_t ff = g_freq_fine;
    if (ff < -60 || ff > 60) {
        ff = 0;                           /* implausible: use nominal */
    }
    uint32_t hz = g_fifo_hz >= 480u ? 480u : 240u;
    /* 10 ns units keep the product in 32 bits */
    uint32_t p10 = (100000000u / hz) * 10000u / (uint32_t)(10000 + 13 * ff);
    g_fifo_sample_ns = p10 * 10u;
}

/* Burst rollover check: read two FIFO words in one transfer; the second tag
 * is a gyro tag only if the chip rolled back from 0x7E to 0x78. */
static void imu_fifo_probe(void)
{
    uint8_t st[2], b[14];
    g_fifo_chunk = 1u;
    os_time_dly(1);                       /* >= 4 samples queued at 480 Hz */
    if (g7_imu_read(IMU_DEV, IMU_FIFO_STATUS1, st, 2u) != 0 ||
        (st[0] | ((st[1] & 1u) << 8)) < 2u ||
        g7_imu_read(IMU_DEV, IMU_FIFO_TAG, b, 14u) != 0) {
        g7_log("imu: fifo rollover probe failed, 1 word per read");
        return;
    }
    if ((b[0] >> 3) == IMU_TAG_GY && (b[7] >> 3) == IMU_TAG_GY) {
        g_fifo_chunk = 9u;
    }
    g7_log("imu: fifo tags %02x %02x -> %u words per read", (unsigned)b[0],
           (unsigned)b[7], (unsigned)g_fifo_chunk);
}

static int imu_fifo_setup(void)
{
    int rc = imu_fifo_config();
    if (rc == 0 && g_fifo_hz) {
        imu_fifo_period();
        imu_fifo_probe();
    }
    g7_imu_fifo_words = g7_imu_fifo_passes = g7_imu_fifo_empty = 0u;
    g7_imu_fifo_flush = g7_imu_fifo_max = g7_imu_fifo_other = g7_imu_fifo_ovr = 0u;
    g_fifo_t0 = (uint32_t)jiffies_msec();
    g7_log("imu: fifo %u Hz rc=%d freq_fine=%d sample %u ns", (unsigned)g_fifo_hz, rc,
           (int)g_freq_fine, (unsigned)g_fifo_sample_ns);
    return rc;
}

/* Drain: mean gyro rate of all queued samples into raw[0..2], accel into
 * raw[3..5], their span into *dt_us.  0 = new data, 1 = nothing new, <0 bus
 * error. */
static int imu_fifo_drain(int16_t raw[6], uint32_t *dt_us)
{
    uint8_t st[2];
    if (g7_imu_read(IMU_DEV, IMU_FIFO_STATUS1, st, 2u) != 0) {
        return -1;
    }
    uint32_t n = st[0] | ((uint32_t)(st[1] & 1u) << 8);
    if (st[1] & 0x40u) {
        g7_imu_fifo_ovr++;
    }
    if (n == 0u) {
        g7_imu_fifo_empty++;
        return 1;
    }
    if ((uint64_t)n * g_fifo_sample_ns > (uint64_t)IMU_FIFO_STALL_MS * 1000000u) {
        g7_imu_fifo_flush++;              /* stalled pass: drop, like the old 50 ms clamp */
        (void)imu_fifo_config();
        return 1;
    }
    if (n > g7_imu_fifo_max) {
        g7_imu_fifo_max = n;
    }
    int32_t sum[3] = { 0, 0, 0 };
    uint32_t m = 0;
    uint8_t b[9u * 7u];
    while (n) {
        uint32_t k = n < g_fifo_chunk ? n : g_fifo_chunk;
        if (g7_imu_read(IMU_DEV, IMU_FIFO_TAG, b, (uint16_t)(k * 7u)) != 0) {
            return -1;
        }
        for (uint32_t i = 0; i < k; i++) {
            const uint8_t *w = &b[i * 7u];
            if ((w[0] >> 3) != IMU_TAG_GY) {
                g7_imu_fifo_other++;
                continue;
            }
            for (int j = 0; j < 3; j++) {
                sum[j] += (int16_t)((uint16_t)w[1 + 2 * j] | ((uint16_t)w[2 + 2 * j] << 8));
            }
            m++;
        }
        n -= k;
    }
    if (m == 0u) {
        return 1;
    }
    uint8_t a[6];
    if (g7_imu_read(IMU_DEV, IMU_OUT_A, a, 6u) != 0) {
        return -1;
    }
    for (int j = 0; j < 3; j++) {
        int32_t v = sum[j];
        raw[j] = (int16_t)((v >= 0 ? v + (int32_t)m / 2 : v - (int32_t)m / 2) / (int32_t)m);
        raw[3 + j] = (int16_t)((uint16_t)a[2 * j] | ((uint16_t)a[2 * j + 1] << 8));
    }
    g7_imu_fifo_words += m;
    g7_imu_fifo_passes++;
    *dt_us = (uint32_t)(((uint64_t)m * g_fifo_sample_ns + 500u) / 1000u);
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
        if (g_fifo_hz) {
            (void)imu_fifo_setup();
        }
    }
    if (g_fifo_apply) {
        g_fifo_apply = 0u;
        g_fifo_hz = g_fifo_req;
        (void)imu_fifo_setup();
        g_last_ms = now;
        return;
    }
    if (g_fifo_hz) {
        int rc = imu_fifo_drain(g_raw, &g_dt_us);
        if (rc < 0) {
            g7_imu_errs++;
        }
        if (rc != 0) {
            return;
        }
        g7_imu_samples++;
        g_dt = (g_dt_us + 500u) / 1000u;
        g_last_ms = now;
        g_new = 1;
        return;
    }
    if (g7_imu_sample(g_raw) != 0) {
        g7_imu_errs++;
        return;
    }
    g7_imu_samples++;
    g_dt = now - g_last_ms;
    g_dt_us = g_dt * 1000u;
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
    g7_gyro_tick_us(&g_gyro, cfg ? cfg : &off, g_raw, g_dt_us, in, layer, req,
                    cfg ? out : &dummy);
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
    if (a[0] == 'f' && a[1] == 'i' && a[2] == 'f' && a[3] == 'o') {
        /* `imu fifo [0|240|480]`: gyro FIFO drain (0 = one sample per pass) */
        const char *q = skip(a + 4);
        if (*q >= '0' && *q <= '9') {
            unsigned hz = 0;
            for (; *q >= '0' && *q <= '9'; q++) {
                hz = hz * 10u + (unsigned)(*q - '0');
            }
            /* applied by app_core (g7_imu_tick), the bus user of the FIFO */
            g_fifo_req = (uint16_t)(imu_bdr_code(hz) == 8u ? 480u
                                    : imu_bdr_code(hz) == 7u ? 240u : 0u);
            g_fifo_apply = 1u;
            g7_log("imu: fifo %u Hz requested", (unsigned)g_fifo_req);
            return;
        }
        uint32_t el = (uint32_t)jiffies_msec() - g_fifo_t0;
        g7_log("imu: fifo %u Hz chunk %u sample %u ns freq_fine %d", (unsigned)g_fifo_hz,
               (unsigned)g_fifo_chunk, (unsigned)g_fifo_sample_ns, (int)g_freq_fine);
        g7_log("imu: fifo passes %u words %u (%u.%u/s) max %u", (unsigned)g7_imu_fifo_passes,
               (unsigned)g7_imu_fifo_words,
               (unsigned)(el ? (uint64_t)g7_imu_fifo_words * 1000u / el : 0u),
               (unsigned)(el ? ((uint64_t)g7_imu_fifo_words * 10000u / el) % 10u : 0u),
               (unsigned)g7_imu_fifo_max);
        g7_log("imu: fifo empty %u flush %u other %u ovr %u", (unsigned)g7_imu_fifo_empty,
               (unsigned)g7_imu_fifo_flush, (unsigned)g7_imu_fifo_other,
               (unsigned)g7_imu_fifo_ovr);
        return;
    }
    if (a[0] == 'b' && a[1] == 'e' && a[2] == 'n') {
        /* `imu bench`: I2C cost, 200 transfers each of 1, 12 and 63 bytes */
        static const uint8_t lens[3] = { 1u, 12u, 63u };
        uint8_t b[63];
        for (int k = 0; k < 3; k++) {
            unsigned errs = 0;
            uint32_t t0 = (uint32_t)jiffies_msec();
            for (int i = 0; i < 200; i++) {
                errs += g7_imu_read(IMU_DEV, lens[k] == 63u ? 0x00u : 0x22u, b, lens[k]) != 0;
            }
            uint32_t ms = (uint32_t)jiffies_msec() - t0;
            g7_log("imu: bench %u B: %u us per read (200 in %u ms) errs %u", (unsigned)lens[k],
                   (unsigned)(ms * 5u), (unsigned)ms, errs);
        }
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
            g7_log("imu: usage: imu who|init|rd [n]|rec [ticks]|fifo [0|240|480]|bench|r dev reg [n]|w dev reg val");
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
    g7_log("imu: usage: imu who | fifo [0|240|480] | bench | r <dev> <reg> [n] | w <dev> <reg> <val>");
}
