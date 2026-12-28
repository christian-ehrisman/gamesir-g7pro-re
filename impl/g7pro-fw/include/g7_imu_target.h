#ifndef G7_IMU_TARGET_H
#define G7_IMU_TARGET_H

#include <stdint.h>
#include "g7_gyro.h"

/* IMU + gyro (notes/19).  Console: imu [status] | who | init | rd N (raw, 20 Hz)
 * | mon N (gyro: yaw pitch roll in 0.1 deg/s, 20 Hz) | zero | stop |
 * r <dev> <reg> [n] | w <dev> <reg> <val>  (dev = 8-bit address d0..d6). */
void g7_imu_console(const char *args);
void g7_imu_poll(void);               /* log-task tick: imu rd stream */
int g7_imu_init(void);                 /* stock id-2 sequence; 0 ok */
int g7_imu_sample(int16_t out[6]);     /* gyro xyz, accel xyz raw */
int g7_imu_sleep(void);                /* power-off: gyro + accel power-down */
extern volatile uint8_t g7_imu_ready;
/* app_core: init after the guard-stable mark, then one sample per tick. */
void g7_imu_tick(uint32_t now_ms);
/* app_core after remap: gyro output (cfg NULL = bias tracking only). */
void g7_imu_apply(const g7_gyro_cfg_t *cfg, const g7_input_t *in, uint8_t layer, uint8_t req,
                  g7_output_t *out);

#endif
