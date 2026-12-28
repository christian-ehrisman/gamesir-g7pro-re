/* Rumble motors through the SDK's MCPWM driver (cpu/br23/mcpwm.c, built as
 * an SDK unit) and cpu.a's GPIO/output-channel helpers.
 *
 * Channels, pins and PWM frequencies are stock v2.55's (init 0x1e07f16,
 * notes/07 §4.6): ch0 PA0 100 Hz, ch1 PB0 18 kHz, ch2 PB7 140 Hz,
 * ch4 PA9 18 kHz, each channel on its own timer.  PA0/PB0/PA9 are the
 * channels' hardware H pins.  PB7 is not (ch2's H pin is PB4 = I2C SCL), so
 * stock routes ch2 to PB7 through output channel 2 and leaves H_EN clear;
 * we do the same, and must never set ch2's H_EN (it would drive SCL).
 *
 * Duty follows stock (0x1e07ad2): cmpl = cmph = tmr_pr * duty / 10000 with
 * the timer kept running.  The SDK's mcpwm_set_duty(0) instead stops the
 * timer with cnt == cmp, which can leave a pin high (the C2 firmware hit
 * this), so it is only used through mcpwm_init with duty 1, as stock does.
 * At 0 every motor pin is detached and driven low as a plain GPIO:
 * hardware-pin channels by clearing H_EN (as the C2 firmware's
 * erm_rumble.c does), PB7 by leaving the output crossbar (BR23 selects an
 * output channel per pin with PU=PD=1 plus OUT/DIE, see cpu.a's
 * gpio_output_channle). */
#include "system/includes.h"
#include "asm/mcpwm.h"
#include "asm/gpio.h"

#include "g7_motor.h"

extern int clk_get(const char *name);
PWM_CH_REG *get_pwm_ch_reg(pwm_ch_num_type index);
PWM_TIMER_REG *get_pwm_timer_reg(pwm_timer_num_type index);
void mcpwm_close(pwm_ch_num_type pwm_ch, pwm_timer_num_type timer_ch);

#define H_EN (1u << 2)

static const struct {
    u8 ch, timer, pin, hw_pin;
    u32 hz;
} k_mot[G7_MOTOR_N] = {
    {pwm_ch0, pwm_timer0, IO_PORTA_00, 1, 100},
    {pwm_ch1, pwm_timer1, IO_PORTB_00, 1, 18000},
    {pwm_ch2, pwm_timer2, IO_PORTB_07, 0, 140},
    {pwm_ch4, pwm_timer4, IO_PORTA_09, 1, 18000},
};

static u16 g_duty[G7_MOTOR_N];
static u8 g_up;
static u32 g_clk;

static void pin_low(u8 pin)
{
    gpio_set_pull_up(pin, 0);
    gpio_set_pull_down(pin, 0);
    gpio_set_die(pin, 1);
    gpio_direction_output(pin, 0);
}

int g7_motor_hw_init(void)
{
    u32 clk = (u32)clk_get("mcpwm");
    g_clk = clk;
    if (clk == 0u) {
        return -1;                    /* no clock: leave the pins low */
    }
    for (unsigned i = 0; i < G7_MOTOR_N; i++) {
        pin_low(k_mot[i].pin);
    }
    for (unsigned i = 0; i < G7_MOTOR_N; i++) {
        struct pwm_platform_data pd = {
            .frequency = k_mot[i].hz,
            .pwm_ch_num = (pwm_ch_num_type)k_mot[i].ch,
            .pwm_timer_num = (pwm_timer_num_type)k_mot[i].timer,
            .duty = 1,                /* stock: nonzero keeps the timer running */
            .pwm_aligned_mode = pwm_edge_aligned,
            .h_pin = k_mot[i].pin,
            .l_pin = (u8)-1,
            .h_pin_output_ch_num = 2, /* stock: PB7 via output channel 2 */
            .l_pin_output_ch_num = 0,
            .complementary_en = 0,
        };
        mcpwm_init(&pd);
        PWM_CH_REG *c = get_pwm_ch_reg((pwm_ch_num_type)k_mot[i].ch);
        c->ch_cmpl = 0;
        c->ch_cmph = 0;
        /* Hardware pins: detached until a nonzero duty (pin is GPIO low).
         * PB7 (ch2): H_EN must stay clear forever, it is PB4 = I2C SCL. */
        c->ch_con0 &= ~H_EN;
        if (!k_mot[i].hw_pin) {
            pin_low(k_mot[i].pin);    /* PB7 off the crossbar until used */
        }
        g_duty[i] = 0;
    }
    g_up = 1;
    return 0;
}

void g7_motor_hw_set(unsigned i, unsigned duty)
{
    if (!g_up || i >= G7_MOTOR_N) {
        return;
    }
    if (duty > 10000u) {
        duty = 10000u;
    }
    if (duty == g_duty[i]) {
        return;
    }
    PWM_TIMER_REG *t = get_pwm_timer_reg((pwm_timer_num_type)k_mot[i].timer);
    PWM_CH_REG *c = get_pwm_ch_reg((pwm_ch_num_type)k_mot[i].ch);
    u32 cmp = t->tmr_pr * duty / 10000u;
    c->ch_cmpl = cmp;
    c->ch_cmph = cmp;
    t->tmr_con |= 0x1u;               /* keep the timer counting (edge mode) */
    if (k_mot[i].hw_pin) {
        if (duty) {
            c->ch_con0 |= H_EN;
        } else {
            c->ch_con0 &= ~H_EN;
        }
    } else if (duty && !g_duty[i]) {
        /* PB7: route output channel 2 = ch2 H (PU=PD=1 + OUT/DIE select). */
        gpio_output_channle(k_mot[i].pin, CH2_CH2_PWM_H);
    } else if (!duty) {
        pin_low(k_mot[i].pin);        /* plain GPIO low, off the crossbar */
    }
    g_duty[i] = (u16)duty;
}

unsigned g7_motor_hw_duty(unsigned i)
{
    return i < G7_MOTOR_N ? g_duty[i] : 0u;
}

uint32_t g7_motor_hw_pr(unsigned i)
{
    if (!g_up || i >= G7_MOTOR_N) {
        return 0u;
    }
    return get_pwm_timer_reg((pwm_timer_num_type)k_mot[i].timer)->tmr_pr;
}

uint32_t g7_motor_hw_clk(void)
{
    return g_clk;
}

void g7_motor_hw_off(void)
{
    if (g_up) {
        for (unsigned i = 0; i < G7_MOTOR_N; i++) {
            g7_motor_hw_set(i, 0);
        }
        for (unsigned i = 0; i < G7_MOTOR_N; i++) {
            mcpwm_close((pwm_ch_num_type)k_mot[i].ch, (pwm_timer_num_type)k_mot[i].timer);
        }
    }
    for (unsigned i = 0; i < G7_MOTOR_N; i++) {
        pin_low(k_mot[i].pin);
    }
    g_up = 0;
}
