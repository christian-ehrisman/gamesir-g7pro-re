/* GameSir G7 Pro / BR23 minimal board bring-up.
 *
 * Currently initializes the PA5 PLED (status LED) exactly like stock
 * pwm_led_init() for a single-IO LED:
 *   - reset JL_PLED CON0..CON3, enable output logic + clear pending
 *   - select BTOSC 24 MHz on P33_CLK_CON0 (0xa6) bits [1:0]
 *   - configure PA5 as output high with PU/PD/DIE set, matching stock
 *     led_pin_set_enable().
 *
 * No flash/VM/BTIF access, no other peripherals. Verified in pi32emu only
 * until confirmed on the live unit.
 */
#include <stdint.h>
#include "g7_board.h"

typedef uint8_t u8;
typedef uint16_t u16;

/* SDK runtime (fw-AC63_BT_SDK cpu/br23/liba/cpu.a). */
extern void p33_tx_1byte(u16 addr, u8 data0);
extern void P33_CON_SET(u16 addr, u8 start, u8 len, u8 data);
extern int gpio_set_pull_up(unsigned int gpio, int value);
extern int gpio_set_pull_down(unsigned int gpio, int value);
extern int gpio_set_die(unsigned int gpio, int value);
extern int gpio_set_output_value(unsigned int gpio, unsigned int value);
extern int gpio_set_direction(unsigned int gpio, unsigned int dir);
extern unsigned int gpio_write(unsigned int gpio, unsigned int value);

#define G7_PLED_BASE        0x001E5200u
#define G7_PLED_CON0        0u   /* word indices, not byte offsets */
#define G7_PLED_CON1        1u
#define G7_PLED_CON2        2u
#define G7_PLED_CON3        3u
#define G7_PLED_OUT_LOGIC   (1u << 4)  /* CON3 bit4: output logic set */
#define G7_PLED_CLR_PEND    (1u << 6)  /* CON3 bit6: clear pending */
#define G7_P3_CLK_CON0      0x00A6u
#define G7_PLED_CLK_BTOSC   2u         /* P33_CLK_CON0[1:0] = BTOSC 24 MHz */

/* Our board map packs (port, pin) as (port << 4) | pin; SDK IO_PORTx_nn uses
 * port * 16 + pin, so pin bytes are directly usable as SDK GPIO numbers. */
#define G7_SDK_GPIO(pin)    ((unsigned int)(pin))

static volatile uint32_t *const g7_pled =
    (volatile uint32_t *)G7_PLED_BASE;

void g7_board_pled_init(void)
{
    /* Stock pwm_led_init() sequence. */
    g7_pled[G7_PLED_CON0] &= ~0x3u; /* disable PWM + breathe */
    g7_pled[G7_PLED_CON0] = 0u;
    g7_pled[G7_PLED_CON1] = 0u;
    g7_pled[G7_PLED_CON2] = 0u;
    g7_pled[G7_PLED_CON3] = 0u;
    g7_pled[G7_PLED_CON3] |= G7_PLED_OUT_LOGIC;
    g7_pled[G7_PLED_CON3] |= G7_PLED_CLR_PEND;

    P33_CON_SET(G7_P3_CLK_CON0, 0u, 2u, G7_PLED_CLK_BTOSC);

    /* Stock led_pin_set_enable(PA5): PU=1, PD=1, DIE=1, OUT=1, DIR=out. */
    const unsigned int pin = G7_SDK_GPIO(G7_PLED_PIN);
    (void)gpio_set_pull_up(pin, 1);
    (void)gpio_set_pull_down(pin, 1);
    (void)gpio_set_die(pin, 1);
    (void)gpio_set_output_value(pin, 1u);
    (void)gpio_set_direction(pin, 0u);
}

void g7_board_pled_set(int on)
{
    (void)gpio_write(G7_SDK_GPIO(G7_PLED_PIN), on ? 1u : 0u);
}

void g7_board_init(void)
{
    g7_board_pled_init();
}
