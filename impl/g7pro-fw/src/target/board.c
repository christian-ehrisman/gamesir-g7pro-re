/* GameSir G7 Pro / BR23 board bring-up.
 *
 * Board-level drivers recovered from stock controller v2.55 disassembly
 * (notes/07-stock-firmware-re-map.md §4.1/§4.2):
 *   - PA5 PLED (status LED) single-IO setup matching pwm_led_init() and
 *     led_pin_set_enable();
 *   - 5-phase key-scan driver matching the stock matrix scan at 0x1e08d00,
 *     plus P33 PR0/PR1 pins through the SDK P33 SPI bridge.
 *
 * No flash/VM/BTIF access, no other peripherals. Verified in pi32emu only
 * until confirmed on the live unit.
 */
#include <stdint.h>
#include "g7_board.h"
#include "g7_keys.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* SDK runtime (fw-AC63_BT_SDK cpu/br23/liba/cpu.a). */
extern void delay(unsigned int count);
extern u8 p33_rx_1byte(u16 addr);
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

/* P33 PR0/PR1 register addresses (SDK p33.h R3_PR_*; low byte selects the
 * register on the P33 SPI bridge). */
#define G7_R3_PR_IN         0x8098u
#define G7_R3_PR_DIR        0x809Au
#define G7_R3_PR_DIE        0x809Bu
#define G7_R3_PR_PU         0x809Cu
#define G7_R3_PR_PD         0x809Du

/* GPIO port register blocks (struct gpio_reg word offsets). */
#define G7_PORT_BASE(port)  (0x001E5000u + (u32)(port) * 0x40u)
#define G7_GPIO_OUT         0u
#define G7_GPIO_IN          1u
#define G7_GPIO_DIR         2u
#define G7_GPIO_DIE         3u
#define G7_GPIO_PU          4u
#define G7_GPIO_PD          5u

static volatile u32 *const g7_porta = (volatile u32 *)G7_PORT_BASE(G7_PORT_A);
static volatile u32 *const g7_portb = (volatile u32 *)G7_PORT_BASE(G7_PORT_B);
static volatile u32 *const g7_portc = (volatile u32 *)G7_PORT_BASE(G7_PORT_C);
static volatile u32 *const g7_portd = (volatile u32 *)G7_PORT_BASE(G7_PORT_D);

/* Our board map packs (port, pin) as (port << 4) | pin; SDK IO_PORTx_nn uses
 * port * 16 + pin, so pin bytes are directly usable as SDK GPIO numbers. */
#define G7_SDK_GPIO(pin)    ((unsigned int)(pin))
#define G7_BIT(pin)         (1u << (pin))

static volatile u32 *const g7_pled =
    (volatile u32 *)G7_PLED_BASE;
static int g_pled_on = 1;

/* --- Direct GPIO helpers matching stock bit operations --- */

static void pin_input_pu(volatile u32 *p, u32 bit)
{
    p[G7_GPIO_PU] |= bit;
    p[G7_GPIO_PD] &= ~bit;
    p[G7_GPIO_DIR] |= bit;
    p[G7_GPIO_DIE] |= bit;
}

static void pin_input_pd(volatile u32 *p, u32 bit)
{
    p[G7_GPIO_PU] &= ~bit;
    p[G7_GPIO_PD] |= bit;
    p[G7_GPIO_DIR] |= bit;
    p[G7_GPIO_DIE] |= bit;
}

static void pin_input_nopull(volatile u32 *p, u32 bit)
{
    p[G7_GPIO_PU] &= ~bit;
    p[G7_GPIO_PD] &= ~bit;
    p[G7_GPIO_DIR] |= bit;
    p[G7_GPIO_DIE] |= bit;
}

static void pin_analog(volatile u32 *p, u32 bit)
{
    p[G7_GPIO_PU] &= ~bit;
    p[G7_GPIO_PD] &= ~bit;
    p[G7_GPIO_DIR] |= bit;
    p[G7_GPIO_DIE] &= ~bit;
}

static void pin_output_low(volatile u32 *p, u32 bit)
{
    p[G7_GPIO_PU] &= ~bit;
    p[G7_GPIO_PD] &= ~bit;
    p[G7_GPIO_DIR] &= ~bit;
    p[G7_GPIO_DIE] |= bit;
    p[G7_GPIO_OUT] &= ~bit;
}

static void pin_output_high(volatile u32 *p, u32 bit)
{
    p[G7_GPIO_PU] &= ~bit;
    p[G7_GPIO_PD] &= ~bit;
    p[G7_GPIO_DIR] &= ~bit;
    p[G7_GPIO_DIE] |= bit;
    p[G7_GPIO_OUT] |= bit;
}

static u32 pin_level(volatile u32 *p, u32 bit)
{
    return (p[G7_GPIO_IN] & bit) != 0u ? 1u : 0u;
}

/* --- P33 PR pins --- */

static void p33_pr_init(u32 pin)
{
    P33_CON_SET(G7_R3_PR_DIR, (u8)pin, 1u, 1u); /* input */
    P33_CON_SET(G7_R3_PR_PU, (u8)pin, 1u, 1u);
    P33_CON_SET(G7_R3_PR_PD, (u8)pin, 1u, 0u);
    P33_CON_SET(G7_R3_PR_DIE, (u8)pin, 1u, 1u);
}

static u32 p33_pr_level(u32 pin)
{
    u8 v = p33_rx_1byte(G7_R3_PR_IN);
    return ((v >> pin) & 1u) != 0u ? 1u : 0u;
}

/* --- PLED (PA5) --- */

static void g7_pled_apply_pin(void)
{
    /* Stock led_pin_set_enable(PA5): PU=1, PD=1, DIE=1, OUT=state, DIR=out. */
    const unsigned int pin = G7_SDK_GPIO(G7_PLED_PIN);
    (void)gpio_set_pull_up(pin, 1);
    (void)gpio_set_pull_down(pin, 1);
    (void)gpio_set_die(pin, 1);
    (void)gpio_set_output_value(pin, g_pled_on ? 1u : 0u);
    (void)gpio_set_direction(pin, 0u);
}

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

    g_pled_on = 1;
    g7_pled_apply_pin();
}

void g7_board_pled_set(int on)
{
    g_pled_on = on ? 1 : 0;
    (void)gpio_write(G7_SDK_GPIO(G7_PLED_PIN), g_pled_on ? 1u : 0u);
}

/* --- Key scan (stock 0x1e08d00 matrix scan) --- */

/* Last scan snapshot exported for the CDC `keys` console diagnostic. */
volatile u32 g7_scan_pre;
volatile u32 g7_scan_phases[5];
volatile u32 g7_scan_key2;

static void g7_key_phase(u8 phase)
{
    /* Each phase drives one row low and leaves the other row pins high-Z
     * (analog, PU/PD cleared), with PA13 as the phase-5 select line. */
    switch (phase) {
    case 1u: /* PB8 low; PA4/PA5/PA7 analog; PA13 high */
        pin_output_low(g7_portb, G7_BIT(8));
        pin_analog(g7_porta, G7_BIT(4));
        pin_analog(g7_porta, G7_BIT(5));
        pin_analog(g7_porta, G7_BIT(7));
        pin_output_high(g7_porta, G7_BIT(13));
        break;
    case 2u: /* PA4 low; PB8/PA5/PA7 analog; PA13 high */
        pin_analog(g7_portb, G7_BIT(8));
        pin_output_low(g7_porta, G7_BIT(4));
        pin_analog(g7_porta, G7_BIT(5));
        pin_analog(g7_porta, G7_BIT(7));
        pin_output_high(g7_porta, G7_BIT(13));
        break;
    case 3u: /* PA5 low; PB8/PA4/PA7 analog; PA13 high */
        pin_analog(g7_portb, G7_BIT(8));
        pin_analog(g7_porta, G7_BIT(4));
        pin_output_low(g7_porta, G7_BIT(5));
        pin_analog(g7_porta, G7_BIT(7));
        pin_output_high(g7_porta, G7_BIT(13));
        break;
    case 4u: /* PA7 low; PB8/PA4/PA5 analog; PA13 high */
        pin_analog(g7_portb, G7_BIT(8));
        pin_analog(g7_porta, G7_BIT(4));
        pin_analog(g7_porta, G7_BIT(5));
        pin_output_low(g7_porta, G7_BIT(7));
        pin_output_high(g7_porta, G7_BIT(13));
        break;
    case 5u: /* all rows analog; PA13 low */
        pin_analog(g7_portb, G7_BIT(8));
        pin_analog(g7_porta, G7_BIT(4));
        pin_analog(g7_porta, G7_BIT(5));
        pin_analog(g7_porta, G7_BIT(7));
        pin_output_low(g7_porta, G7_BIT(13));
        break;
    default:
        break;
    }
    delay(G7_DELAY_24M(20));
}

static void g7_board_pins_init(void)
{
    /* Stock board init 0x1e0beaa..0x1e0c0b8.  All pins are configured to
     * match stock final state; PA5 is owned by the PLED/scan path and is
     * reconfigured per scan phase.  PA14 output high is included because
     * stock keeps it high from board init and the live face-button pins
     * (PA15/PR0/PB2/PB1) were stuck high without the rest of this setup. */
    /* Board/face-button common and pedestal/dock control outputs. */
    pin_output_high(g7_porta, G7_BIT(14)); /* PA14: stock OUT=1 */
    pin_output_low(g7_porta, G7_BIT(6));   /* PA6: stock OUT=0 */
    pin_output_low(g7_portd, G7_BIT(5));   /* PD5: stock OUT=0 */
    /* PA1: stock board init calls 0x1e07900(1), which clears PORTA.OUT
     * bit1 -> output LOW (high only in sleep/pre-reset/wake paths). */
    pin_output_low(g7_porta, G7_BIT(1));
    pin_input_pu(g7_portb, G7_BIT(5));     /* PB5 */
    pin_input_nopull(g7_porta, G7_BIT(8)); /* PA8 dock detect */
    pin_input_nopull(g7_portc, G7_BIT(3)); /* PC3 */
    pin_analog(g7_portb, G7_BIT(3));       /* PB3  ADC */
    pin_analog(g7_portb, G7_BIT(10));      /* PB10 ADC */
    pin_analog(g7_porta, G7_BIT(12));      /* PA12 ADC */
    pin_analog(g7_portc, G7_BIT(4));       /* PC4  ADC/RGB */
    pin_analog(g7_porta, G7_BIT(10));      /* PA10 ADC */
    /* Key-scan inputs. */
    pin_input_pu(g7_porta, G7_BIT(15));  /* PA15 */
    pin_input_pu(g7_portb, G7_BIT(1));   /* PB1 */
    pin_input_pu(g7_portb, G7_BIT(2));   /* PB2 */
    pin_input_pu(g7_portb, G7_BIT(11));  /* PB11 */
    pin_input_pu(g7_portc, G7_BIT(1));   /* PC1 */
    pin_input_pu(g7_portc, G7_BIT(2));   /* PC2 */
    pin_input_pd(g7_porta, G7_BIT(11));  /* PA11 */
    pin_input_pd(g7_porta, G7_BIT(2));   /* PA2 */
    pin_input_pu(g7_portc, G7_BIT(0));   /* PC0 */
    pin_input_pu(g7_portb, G7_BIT(9));   /* PB9 */
    pin_input_pu(g7_portc, G7_BIT(7));   /* PC7 */
    pin_input_nopull(g7_portb, G7_BIT(8));  /* PB8 */
    pin_input_nopull(g7_porta, G7_BIT(4));  /* PA4 */
    pin_input_nopull(g7_porta, G7_BIT(7));  /* PA7 */
    pin_input_nopull(g7_porta, G7_BIT(13)); /* PA13 */
}

void g7_board_key_scan_init(void)
{
    g7_board_pins_init();
    p33_pr_init(0u); /* PR0 */
    p33_pr_init(1u); /* PR1 */
}

void g7_board_key_scan(uint32_t *key1, uint32_t *key2)
{
    g7_key_scan_snapshot_t snap;
    g7_key_scan_t scan;
    u32 pre = 0u;

    snap.extra_bit28 = 0u;

    /* Stock prologue: PA13 output high; stick-disabled path delays 200. */
    pin_output_high(g7_porta, G7_BIT(13));
    delay(G7_DELAY_24M(200));

    /* Pre-phase direct pin reads (PB1/PB2/PR0/PA15 high, PB11 low). */
    if (pin_level(g7_portb, G7_BIT(1)))
        pre |= G7_KEY_PIN_PB1;
    if (pin_level(g7_portb, G7_BIT(2)))
        pre |= G7_KEY_PIN_PB2;
    if (p33_pr_level(0u))
        pre |= G7_KEY_PIN_PR0;
    if (pin_level(g7_porta, G7_BIT(15)))
        pre |= G7_KEY_PIN_PA15;

    /* Pull-ups for the scanned columns, enabled only during the scan. */
    g7_portc[G7_GPIO_PU] |= G7_BIT(0);
    g7_portb[G7_GPIO_PU] |= G7_BIT(9);
    g7_portc[G7_GPIO_PU] |= G7_BIT(7);

    if (pin_level(g7_portb, G7_BIT(11)))
        pre |= G7_KEY_PIN_PB11;
    snap.pre = pre;

    /* Phase 1 (PB8 low): PC0, PR1, PB9, PC7. */
    g7_key_phase(1u);
    {
        u32 p = 0u;
        if (pin_level(g7_portc, G7_BIT(0))) p |= G7_KEY_PIN_PC0;
        if (p33_pr_level(1u)) p |= G7_KEY_PIN_PR1;
        if (pin_level(g7_portb, G7_BIT(9))) p |= G7_KEY_PIN_PB9;
        if (pin_level(g7_portc, G7_BIT(7))) p |= G7_KEY_PIN_PC7;
        snap.phase[0] = p;
    }
    /* Phase 2 (PA4 low): PC0, PR1, PB9, PC7. */
    g7_key_phase(2u);
    {
        u32 p = 0u;
        if (pin_level(g7_portc, G7_BIT(0))) p |= G7_KEY_PIN_PC0;
        if (p33_pr_level(1u)) p |= G7_KEY_PIN_PR1;
        if (pin_level(g7_portb, G7_BIT(9))) p |= G7_KEY_PIN_PB9;
        if (pin_level(g7_portc, G7_BIT(7))) p |= G7_KEY_PIN_PC7;
        snap.phase[1] = p;
    }
    /* Phase 3 (PA5 low): PB9, PC7. */
    g7_key_phase(3u);
    {
        u32 p = 0u;
        if (pin_level(g7_portb, G7_BIT(9))) p |= G7_KEY_PIN_PB9;
        if (pin_level(g7_portc, G7_BIT(7))) p |= G7_KEY_PIN_PC7;
        snap.phase[2] = p;
    }
    /* Phase 4 (PA7 low): PC0, PR1, PB9, PC7. */
    g7_key_phase(4u);
    {
        u32 p = 0u;
        if (pin_level(g7_portc, G7_BIT(0))) p |= G7_KEY_PIN_PC0;
        if (p33_pr_level(1u)) p |= G7_KEY_PIN_PR1;
        if (pin_level(g7_portb, G7_BIT(9))) p |= G7_KEY_PIN_PB9;
        if (pin_level(g7_portc, G7_BIT(7))) p |= G7_KEY_PIN_PC7;
        snap.phase[3] = p;
    }
    /* Phase 5 (PA13 low): PC0, PR1, PB9, PC7, PC1, PC2. */
    g7_key_phase(5u);
    {
        u32 p = 0u;
        if (pin_level(g7_portc, G7_BIT(0))) p |= G7_KEY_PIN_PC0;
        if (p33_pr_level(1u)) p |= G7_KEY_PIN_PR1;
        if (pin_level(g7_portb, G7_BIT(9))) p |= G7_KEY_PIN_PB9;
        if (pin_level(g7_portc, G7_BIT(7))) p |= G7_KEY_PIN_PC7;
        if (pin_level(g7_portc, G7_BIT(1))) p |= G7_KEY_PIN_PC1;
        if (pin_level(g7_portc, G7_BIT(2))) p |= G7_KEY_PIN_PC2;
        snap.phase[4] = p;
    }

    /* Key2: PA11/PA2 high after phase 5. */
    {
        u32 k2 = 0u;
        if (pin_level(g7_porta, G7_BIT(11))) k2 |= G7_KEY_PIN_PA11;
        if (pin_level(g7_porta, G7_BIT(2))) k2 |= G7_KEY_PIN_PA2;
        snap.key2 = k2;
    }

    /* Cleanup: release column pull-ups, PA13 output low. */
    g7_portc[G7_GPIO_PU] &= ~G7_BIT(0);
    g7_portb[G7_GPIO_PU] &= ~G7_BIT(9);
    g7_portc[G7_GPIO_PU] &= ~G7_BIT(7);
    pin_output_low(g7_porta, G7_BIT(13));

    /* The scan leaves PA5 analog; restore the PLED output state. */
    g7_pled_apply_pin();

    g7_scan_pre = snap.pre;
    for (u32 i = 0; i < 5u; i++) {
        g7_scan_phases[i] = snap.phase[i];
    }
    g7_scan_key2 = snap.key2;
    g7_keys_decode_scan(&snap, &scan);
    if (key1)
        *key1 = scan.key1;
    if (key2)
        *key2 = scan.key2;
}

int g7_board_isp_combo(void)
{
    /* Stock UBOOT combo (0x1e0c190..0x1e0c1ee): key1 & (Home|Options) both
     * active.  This runs before the normal board/key-scan init, so apply the
     * full stock board pin state first: PA1 low and PA14 high are required
     * for the button/EEPROM circuitry, and the stock scan prologue drives
     * PA13 high with PB8/PA4/PA7 analog while PA5 is the phase-3 row. */
    g7_board_pins_init();
    pin_output_high(g7_porta, G7_BIT(13));
    /* Stock scan enables the scanned-column pull-ups before reading PB11. */
    pin_input_pu(g7_portc, G7_BIT(0));
    pin_input_pu(g7_portb, G7_BIT(9));
    pin_input_pu(g7_portc, G7_BIT(7));
    for (volatile int i = 0; i < 4000; i++) {
    }
    if (pin_level(g7_portb, G7_BIT(11))) {
        return 0; /* Home (PB11 low) not held */
    }
    /* Phase 3: PB8/PA4/PA7 high-Z analog, PA5 low, PA13 high. */
    pin_analog(g7_portb, G7_BIT(8));
    pin_analog(g7_porta, G7_BIT(4));
    pin_analog(g7_porta, G7_BIT(7));
    pin_output_low(g7_porta, G7_BIT(5));
    pin_output_high(g7_porta, G7_BIT(13));
    for (volatile int i = 0; i < 4000; i++) {
    }
    if (pin_level(g7_portc, G7_BIT(7))) {
        return 0; /* Options/Menu (PC7 low) not held */
    }
    return 1;
}

void g7_board_init(void)
{
    g7_board_pled_init();
    g7_board_key_scan_init();
}
