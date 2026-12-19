#include <stdio.h>
#include "g7_board.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void)
{
    /* Pin packing. */
    CHECK(G7_PIN(G7_PORT_A, 0) == 0x00);
    CHECK(G7_PIN(G7_PORT_B, 7) == 0x17);
    CHECK(G7_PIN(G7_PORT_C, 5) == 0x25);
    CHECK(G7_PIN(G7_PORT_D, 15) == 0x3F);

    /* Rumble motors: four channels, expected pins/frequencies, all distinct. */
    uint8_t motor_pins[G7_MOTOR_COUNT] = {
        G7_MOTOR_CH0_PIN, G7_MOTOR_CH1_PIN, G7_MOTOR_CH2_PIN, G7_MOTOR_CH4_PIN
    };
    CHECK(G7_MOTOR_CH0_PIN == G7_PIN(G7_PORT_A, 0));
    CHECK(G7_MOTOR_CH1_PIN == G7_PIN(G7_PORT_B, 0));
    CHECK(G7_MOTOR_CH2_PIN == G7_PIN(G7_PORT_B, 7));
    CHECK(G7_MOTOR_CH4_PIN == G7_PIN(G7_PORT_A, 9));
    CHECK(G7_MOTOR_CH0_HZ == 100 && G7_MOTOR_CH1_HZ == 18000);
    CHECK(G7_MOTOR_CH2_HZ == 140 && G7_MOTOR_CH4_HZ == 18000);
    for (unsigned i = 0; i < G7_MOTOR_COUNT; i++) {
        for (unsigned j = i + 1; j < G7_MOTOR_COUNT; j++) {
            CHECK(motor_pins[i] != motor_pins[j]);
        }
    }
    CHECK(G7_PROFILE_RUMBLE_OFF_CH2 == 0xF8 && G7_PROFILE_RUMBLE_OFF_CH0 == 0xFA);
    CHECK(G7_PROFILE_RUMBLE_OFF_CH1 == 0xFC && G7_PROFILE_RUMBLE_OFF_CH4 == 0xFE);

    /* RGB SPI1 + PLED. */
    CHECK(G7_RGB_SPI_MOSI == G7_PIN(G7_PORT_C, 5));
    CHECK(G7_RGB_SPI_CLK == G7_PIN(G7_PORT_C, 4));
    CHECK(G7_RGB_SPI_MISO == G7_PIN(G7_PORT_C, 3));
    CHECK(G7_RGB_SPI_HZ == 6700000u);
    CHECK(G7_RGB_TABLE_BYTES * 8 + 2 == G7_RGB_BITSTREAM_LEN);
    CHECK(G7_PLED_PIN == G7_PIN(G7_PORT_A, 5));

    /* hjc723 sticks UART2. */
    CHECK(G7_STICK_UART_RX_PIN == G7_PIN(G7_PORT_A, 3));
    CHECK(G7_STICK_UART_TX_PIN == -1);
    CHECK(G7_STICK_FRAME_ID_LX == 0xAA && G7_STICK_FRAME_ID_LY == 0x55);
    CHECK(G7_STICK_FRAME_ID_RX == 0xCC && G7_STICK_FRAME_ID_RY == 0x33);

    /* I2C / EEPROM / SCC. */
    CHECK(G7_I2C_SCL_PIN == G7_PIN(G7_PORT_B, 4));
    CHECK(G7_I2C_SDA_PIN == G7_PIN(G7_PORT_B, 6));
    CHECK(G7_I2C_HZ == 480000u);
    CHECK((G7_EEPROM_ADDR_W & 1u) == 0 && G7_EEPROM_ADDR_R == G7_EEPROM_ADDR_W + 1u);
    CHECK(G7_EEPROM_SENSOR_REC == 0x1840u);

    /* ADC slots: 5 pin-backed channels + mux + VBAT. */
    CHECK(G7_ADC_SLOT_COUNT == 7);
    CHECK(G7_ADC_SLOT0_PIN == G7_PIN(G7_PORT_B, 3) && G7_ADC_SLOT0_CH == 0x6);
    CHECK(G7_ADC_SLOT1_PIN == G7_PIN(G7_PORT_B, 10) && G7_ADC_SLOT1_CH == 0x9);
    CHECK(G7_ADC_SLOT2_PIN == G7_PIN(G7_PORT_C, 4) && G7_ADC_SLOT2_CH == 0xA);
    CHECK(G7_ADC_SLOT3_PIN == G7_PIN(G7_PORT_A, 10) && G7_ADC_SLOT3_CH == 0x3);
    CHECK(G7_ADC_SLOT4_PIN == G7_PIN(G7_PORT_A, 12) && G7_ADC_SLOT4_CH == 0x4);
    CHECK(G7_ADC_SLOT5_PIN == -1 && G7_ADC_SLOT5_CH == 0xF);
    CHECK(G7_ADC_SLOT6_VBAT_CH == 0x50000F);
    CHECK(G7_PEDESTAL_PWR_PIN == G7_PIN(G7_PORT_A, 6));
    CHECK(G7_DOCK_DETECT_PIN == G7_PIN(G7_PORT_A, 8));

    printf("test_board: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
