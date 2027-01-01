#ifndef G7_GYRO_H
#define G7_GYRO_H

#include <stdint.h>
#include "g7_input.h"

/* Gyro lab (notes/12 §4.3/§7.3, notes/19): IMU rates -> mouse, stick or
 * D-pad.  Hardware-independent; the target feeds raw LSM6DSV16B-class samples
 * (gyro 70 mdps/LSB at +-2000 dps, accel 0.122 mg/LSB at +-4 g).
 *
 * Body axes measured live 2026-12-22 (notes/19): gyro X ~ face normal, Y
 * left/right, Z front/back; accel Z is mirrored against the gyro.  In the
 * user frame: yaw right = -gx, nose up = +gy, roll right = +gz, up vector =
 * (ax, ay, -az).  "Right" for roll is how people turn a held pad: a
 * left/right sweep is mostly front-back-axis rotation with gz the same sign
 * as gx, so roll right = -gz (2026-12-22 recording, notes/19). */

enum { G7_GYRO_OFF = 0, G7_GYRO_MOUSE, G7_GYRO_RSTICK, G7_GYRO_LSTICK, G7_GYRO_DPAD,
       G7_GYRO_MODES };
enum { G7_GACT_ALWAYS = 0,   /* on; held button = clutch (pause) */
       G7_GACT_ADS_LT,       /* on while LT > 30 % */
       G7_GACT_HOLD,         /* on while button held */
       G7_GACT_TOGGLE,       /* button press toggles */
       G7_GACT_SHIFT,        /* on while a shift layer (1-4) is active */
       G7_GACT_COUNT };
enum { G7_GSPACE_WORLD = 0,  /* default, "yaw+roll": horizontal = |yaw,roll| signed by
                                yaw+roll and faded to 0 as they oppose (gain 1 for any
                                same-sign mix), vertical = pitch.  Grip-independent: a
                                face-up grip turns by rolling (notes/19). */
       G7_GSPACE_LOCAL_YAW,  /* body yaw + pitch */
       G7_GSPACE_LOCAL_ROLL, /* body roll + pitch */
       G7_GSPACE_PLAYER,     /* player space (Jibb Smart): turn about gravity, x1.41
                                relax, capped at |yaw,roll|; was value 0 until 2026-12-23 */
       G7_GSPACE_COUNT };
#define G7_GYRO_INV_X 0x01u
#define G7_GYRO_INV_Y 0x02u
#define G7_GYRO_SMOOTH_N 4        /* window in 10 ms units: 40 ms (time-based since
                                     2027-01-01, same at 10 ms ticks; notes/30) */
#define G7_GYRO_SMOOTH_SLOTS 20u  /* ring entries: 40 ms at 2 ms ticks */

/* Per-profile settings; p1..p6 are the workbench slider values verbatim
 * (p5, p6 live in the blob's former reserved bytes 9, 10; 0 = default):
 *   MOUSE : p1/10 counts-scale (x4 counts per degree), p2 % extra gain
 *           reached at p5 deg/s (linear from 0, default 80), p3/10 deg/s
 *           tightening (below it gain scales with speed), p4 % vertical:
 *           horizontal ratio, p6/10 deg/s soft smoothing threshold
 *   STICK : p1*4 % gain, p2*0.35 % anti-deadzone, 50+3*p3 deg/s full
 *           deflection, p4/50 response exponent
 *   DPAD  : p1*0.6 deg pitch engage, p2*0.4 deg roll engage, p3/5 deg
 *           release hysteresis, p4 > 65 = 8-way */
typedef struct {
    uint8_t mode, act, btn, space;
    uint8_t p1, p2, p3, p4;
    uint8_t flags;
    uint8_t p5, p6;
} g7_gyro_cfg_t;

/* Requests from remap bindings (MSE codes 0x30..0x33), held bits. */
#define G7_GREQ_SNIPER   0x01u   /* mouse x0.4 */
#define G7_GREQ_CLUTCH   0x02u
#define G7_GREQ_ENABLE   0x04u
#define G7_GREQ_RECENTER 0x08u   /* edge */

typedef struct {
    /* bias (raw LSB, Q4) and stillness tracking */
    int32_t bias[3];
    uint8_t bias_valid;
    uint8_t bias_src;            /* G7_BIAS_* */
    int16_t acc_off[3];          /* factory accel offsets, raw axes (AX holds mean-8192) */
    uint16_t still_n;
    uint32_t still_us;           /* time in the current still window */
    int32_t still_sum[3];
    int16_t still_min[3], still_max[3];
    int16_t still_amin[3], still_amax[3];
    /* explicit zeroing (imu zero) */
    uint32_t zero_left_us;
    uint16_t zero_n;
    int32_t zero_sum[3];
    int8_t zero_result;          /* 1 ok, -1 moved, 0 none */
    /* gravity low-pass (raw accel Q4, user frame) */
    int32_t grav[3];
    uint8_t grav_valid;
    /* activation */
    uint8_t toggled, prev_btn, active;
    /* mouse sub-count remainders (counts Q16) */
    int32_t rem_x, rem_y;
    /* mouse soft smoothing ring (user-frame rates, LSB) */
    int32_t sm_x[G7_GYRO_SMOOTH_SLOTS], sm_y[G7_GYRO_SMOOTH_SLOTS];
    uint16_t sm_dt[G7_GYRO_SMOOTH_SLOTS];   /* us each entry covers */
    uint8_t sm_i;
    /* dpad */
    int32_t ref[3];              /* reference up vector, Q12 unit */
    uint8_t ref_valid, dpad_bits;
    /* telemetry: last user-frame rates, mdps */
    int32_t yaw_mdps, pitch_mdps, roll_mdps;
} g7_gyro_t;

#define G7_BIAS_NONE    0u
#define G7_BIAS_FACTORY 1u       /* stock EEPROM 0x1820 record (read-only) */
#define G7_BIAS_LEARNED 2u       /* stillness learner or `imu zero` */

/* Stock factory IMU calibration, EEPROM 0x1820 (notes/20 §3): 14 bytes =
 * int16 LE [AY, AX-8192, AZ, GY, GZ, GX] + magic 0x68 0x67, ST register
 * axes.  Seeds the gyro bias (as G7_BIAS_FACTORY) and accel offsets.
 * Returns 1 applied, 0 bad magic, -1 implausible values (nothing applied). */
#define G7_IMU_FACTORY_ADDR 0x1820u
#define G7_IMU_FACTORY_LEN  14u
int g7_gyro_seed_factory(g7_gyro_t *g, const uint8_t rec[G7_IMU_FACTORY_LEN]);

void g7_gyro_init(g7_gyro_t *g);
/* Start a still-bias capture of n x 10 ms (300 = 3 s, whatever the tick
 * rate); result in g->zero_result. */
void g7_gyro_zero(g7_gyro_t *g, uint16_t ticks);
/* One tick.  raw = gyro xyz, accel xyz (NULL = no new sample); dt_ms 1..50.
 * Applies the configured output onto out (mouse deltas added, stick
 * replaced/added, dpad bits ORed).  layer = active remap layer, req =
 * G7_GREQ_* bits. */
void g7_gyro_tick(g7_gyro_t *g, const g7_gyro_cfg_t *c, const int16_t *raw, uint32_t dt_ms,
                  const g7_input_t *in, uint8_t layer, uint8_t req, g7_output_t *out);
/* Same with dt in microseconds (100..50000): raw gyro is then the mean rate
 * over dt, e.g. the IMU FIFO samples drained since the last tick (notes/30). */
void g7_gyro_tick_us(g7_gyro_t *g, const g7_gyro_cfg_t *c, const int16_t *raw, uint32_t dt_us,
                     const g7_input_t *in, uint8_t layer, uint8_t req, g7_output_t *out);

/* Helpers exposed for tests. */
uint32_t g7_gyro_isqrt(uint32_t v);
int32_t g7_gyro_curve(int32_t v_q12, uint32_t exp_q8);   /* v^exp, Q12 */

#endif
