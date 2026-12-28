#ifndef G7_MOTOR_H
#define G7_MOTOR_H

/* Rumble motor hardware (SDK unit src/sdk_bt/g7_motor.c; emulator stubs in
 * src/target/g7_bt_emu.c).  Index i is the motor slot, not the MCPWM
 * channel:  0 = ch0 PA0 100 Hz, 1 = ch1 PB0 18 kHz, 2 = ch2 PB7 140 Hz,
 * 3 = ch4 PA9 18 kHz (stock v2.55 init 0x1e07f16). */

#include <stdint.h>

#define G7_MOTOR_N 4u

int g7_motor_hw_init(void);                 /* 0 ok, -1 no MCPWM clock */
void g7_motor_hw_set(unsigned i, unsigned duty);   /* duty 0..10000 */
unsigned g7_motor_hw_duty(unsigned i);
uint32_t g7_motor_hw_pr(unsigned i);       /* timer period register */
uint32_t g7_motor_hw_clk(void);            /* MCPWM clock at init */
void g7_motor_hw_off(void);                 /* all off, timers closed, pins low */

#endif
