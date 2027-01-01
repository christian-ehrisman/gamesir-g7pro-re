#ifndef G7_BOARD_H
#define G7_BOARD_H

#include <stdint.h>

/* GameSir G7 Pro (JieLi AC695X / BR23) board pin & channel map.
 *
 * Recovered from stock controller v2.55 disassembly:
 * notes/07-stock-firmware-re-map.md §4.1 (register-level init) and §4.1.1
 * (peripheral ownership). Register bases/bit positions live in the JieLi SDK
 * (PORTA..PORTD, IOMAP, MCPWM, SPI1, UART2, IIC, ADC, PLED).
 *
 * Treat as verified from code, not yet measured on hardware: confirm each
 * line on a board before enabling the corresponding target driver. */

/* Port identifiers (PORTA..PORTD are 0x40 bytes apart; base 0x1e5000). */
#define G7_PORT_A 0u
#define G7_PORT_B 1u
#define G7_PORT_C 2u
#define G7_PORT_D 3u

/* Pack a (port, pin) into one byte for tables/tests. */
#define G7_PIN(port, num) ((uint8_t)(((port) << 4) | ((num) & 0x0Fu)))

/* --- Rumble motors (MCPWM, base 0x1e3000, init 0x1e07f16) ---
 * Channel -> timer -> pin -> PWM frequency. Stock drives channels 0,1,2,4
 * (channel 3 unused); assignment to physical left/right motors is not yet
 * confirmed. Duty helper 0x1e07ad2: cmpl/ch = tmr_pr * duty / 10000. */
#define G7_MOTOR_COUNT        4u
#define G7_MOTOR_CH0_CHANNEL  0u
#define G7_MOTOR_CH0_TIMER    0u
#define G7_MOTOR_CH0_PIN      G7_PIN(G7_PORT_A, 0u)   /* PA0 */
#define G7_MOTOR_CH0_HZ       100u
#define G7_MOTOR_CH1_CHANNEL  1u
#define G7_MOTOR_CH1_TIMER    1u
#define G7_MOTOR_CH1_PIN      G7_PIN(G7_PORT_B, 0u)   /* PB0 */
#define G7_MOTOR_CH1_HZ       18000u
#define G7_MOTOR_CH2_CHANNEL  2u
#define G7_MOTOR_CH2_TIMER    2u
#define G7_MOTOR_CH2_PIN      G7_PIN(G7_PORT_B, 7u)   /* PB7 */
#define G7_MOTOR_CH2_HZ       140u
#define G7_MOTOR_CH4_CHANNEL  4u
#define G7_MOTOR_CH4_TIMER    4u
#define G7_MOTOR_CH4_PIN      G7_PIN(G7_PORT_A, 9u)   /* PA9 */
#define G7_MOTOR_CH4_HZ       18000u

/* Profile rumble-intensity byte -> MCPWM channel (map at 0x1e16ebc). */
#define G7_PROFILE_RUMBLE_OFF_CH2 0xF8u
#define G7_PROFILE_RUMBLE_OFF_CH0 0xFAu
#define G7_PROFILE_RUMBLE_OFF_CH1 0xFCu
#define G7_PROFILE_RUMBLE_OFF_CH4 0xFEu

/* --- RGB LED chain (SPI1 @ 0x1e1d00, staging 0x1e07a00/0x1e079cc) ---
 * 27-byte source table at 0xf980+0xf2e4 expands MSB-first to 216 bytes
 * (8 SPI bytes per bit pair) plus 2 trailing bytes -> 218-byte frame. */
#define G7_RGB_SPI_MOSI       G7_PIN(G7_PORT_C, 5u)   /* PC5 DO */
#define G7_RGB_SPI_CLK        G7_PIN(G7_PORT_C, 4u)   /* PC4 CLK */
#define G7_RGB_SPI_MISO       G7_PIN(G7_PORT_C, 3u)   /* PC3 DI */
#define G7_RGB_SPI_HZ         6700000u
#define G7_RGB_TABLE_BYTES    27u
#define G7_RGB_BITSTREAM_LEN  218u

/* --- Status / PLED LED (JL_PLED @ 0x1e5200, init 0x1e491ca) --- */
#define G7_PLED_PIN           G7_PIN(G7_PORT_A, 5u)   /* PA5, active high */

/* --- Sticks: external hjc723 over UART2 (base 0x1e2200) ---
 * 4-byte frames [ID, val_hi, val_lo, CRC8 poly 0x31 init 0];
 * IDs: 0xAA=LX, 0x55=LY, 0xCC=RX, 0x33=RY. Requested 470,588 baud. */
#define G7_STICK_UART_RX_PIN  G7_PIN(G7_PORT_A, 3u)   /* PA3 */
#define G7_STICK_UART_TX_PIN  (-1)                    /* unused (tx=-1) */
#define G7_STICK_UART_BAUD    470588u
#define G7_STICK_CENTER       0x2000u
#define G7_STICK_SPAN         0x3FFEu
#define G7_STICK_RANGE        0x1333u
#define G7_STICK_FRAME_ID_LX  0xAAu
#define G7_STICK_FRAME_ID_LY  0x55u
#define G7_STICK_FRAME_ID_RX  0xCCu
#define G7_STICK_FRAME_ID_RY  0x33u

/* --- I2C bus (JL_IIC @ 0x1e2400, init 0x1e07ffa) ---
 * Shared by 24C64 EEPROM (0xa0/0xa1), IMU and SCC auth. */
#define G7_I2C_SCL_PIN        G7_PIN(G7_PORT_B, 4u)   /* PB4 */
#define G7_I2C_SDA_PIN        G7_PIN(G7_PORT_B, 6u)   /* PB6 */
#define G7_I2C_HZ             480000u
/* IMU transfers only (the EEPROM keeps G7_I2C_HZ): nominal 1 MHz, the
 * LSM6DSV16B maximum.  Measured 2027-01-01: a byte takes ~21 nominal clock
 * periods + 6 us, so the real SCL is below nominal; 12-byte read 765 -> 420 us,
 * 0 errors (notes/30, physical-compensation register). */
#define G7_I2C_IMU_HZ         1000000u

/* CPU (sys/hsb) clock, set once at boot by clk_early_init() and never changed
 * at runtime (the FreeRTOS tick is programmed from it once).  48 MHz since
 * 2027-01-01 (was 24): JieLi's BR23 keyboard board runs BT at 48 MHz
 * (CONFIG_BT_NORMAL_HZ), the app loop was CPU bound (notes/30).  The lsb clock
 * (I2C, SPI, ADC, MCPWM; SDK limit 32 MHz) stays 24 MHz: hsb/2.  g7_bt_start()
 * checks sys against this value instead of the SDK demo board's BT_NORMAL_HZ. */
#define G7_SYS_HZ             48000000u
/* delay() is a CPU-cycle loop: count that takes as long as n did at 24 MHz. */
#define G7_DELAY_24M(n)       ((n) * (G7_SYS_HZ / 24000000u))
#define G7_EEPROM_ADDR_W      0xA0u                   /* 7-bit 0x50 */
#define G7_EEPROM_ADDR_R      0xA1u
#define G7_EEPROM_SENSOR_REC  0x1840u                 /* len 3 */
#define G7_I2C_SCC_ADDR_W     0x40u
#define G7_I2C_SCC_ADDR_R     0x41u

/* --- ADC / battery / dock (JL_ADC @ 0x1e3100, table 0x1e2ee1c) --- */
#define G7_ADC_SLOT_COUNT     7u
#define G7_ADC_SLOT0_PIN      G7_PIN(G7_PORT_B, 3u)   /* PB3, ch6 */
#define G7_ADC_SLOT0_CH       0x6u
#define G7_ADC_SLOT1_PIN      G7_PIN(G7_PORT_B, 10u)  /* PB10, ch9 */
#define G7_ADC_SLOT1_CH       0x9u
#define G7_ADC_SLOT2_PIN      G7_PIN(G7_PORT_C, 4u)   /* PC4, chA */
#define G7_ADC_SLOT2_CH       0xAu
#define G7_ADC_SLOT3_PIN      G7_PIN(G7_PORT_A, 10u)  /* PA10, ch3 */
#define G7_ADC_SLOT3_CH       0x3u
#define G7_ADC_SLOT4_PIN      G7_PIN(G7_PORT_A, 12u)  /* PA12, ch4 */
#define G7_ADC_SLOT4_CH       0x4u
#define G7_ADC_SLOT5_PIN      (-1)                    /* mux, chF */
#define G7_ADC_SLOT5_CH       0xFu
#define G7_ADC_SLOT6_VBAT_CH  0x50000Fu               /* VBAT (internal) */

#define G7_PEDESTAL_PWR_PIN   G7_PIN(G7_PORT_A, 6u)   /* PA6, active high */
#define G7_DOCK_DETECT_PIN    G7_PIN(G7_PORT_A, 8u)   /* PA8, input */

/* Target board bring-up implemented in src/target/board.c. */
void g7_board_init(void);
void g7_board_pled_init(void);
void g7_board_pled_set(int on);
void g7_board_key_scan_init(void);
/* Run one stock-equivalent key matrix scan; outputs raw key1/key2 words.
 * Snapshot masks follow g7_keys.h (bit=1 means the sampled pin was HIGH). */
void g7_board_key_scan(uint32_t *key1, uint32_t *key2);
/* Early boot check for the stock UBOOT combo: Home (PB11 low) + Options
 * (PC7 low while PA5 drives the scan row low). Configures only the pins it
 * reads and returns 1 if all three samples see both keys held. */
int g7_board_isp_combo(void);

#endif /* G7_BOARD_H */
