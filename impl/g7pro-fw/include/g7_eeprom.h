#ifndef G7_EEPROM_H
#define G7_EEPROM_H

#include <stdint.h>

/* Read-only 24C64 EEPROM access on the BR23 hardware I2C bus (PB4 SCL,
 * PB6 SDA, 480 kHz; notes/07-stock-firmware-re-map.md §4.1.1).
 *
 * Only probe/read transactions are implemented.  Every bus wait is bounded
 * (G7_IIC_SPIN) so an absent or wedged device cannot hang the boot task.
 * Stock reads its sensor record at address 0x1840 (3 bytes) on boot. */

#define G7_EEPROM_SIZE          8192u   /* 24C64 */
#define G7_EEPROM_ADDR          0xA0u   /* 8-bit write address (7-bit 0x50) */
#define G7_EEPROM_SENSOR_ADDR   0x1840u
#define G7_EEPROM_SENSOR_LEN    3u

/* Status values (exported as u32 for diagnostics / emulator tests). */
#define G7_EEPROM_STATUS_UNINIT   0u
#define G7_EEPROM_STATUS_OK       1u
#define G7_EEPROM_STATUS_INIT_ERR 2u
#define G7_EEPROM_STATUS_ABSENT   3u
#define G7_EEPROM_STATUS_READ_ERR 4u

/* Exported diagnostics (diagnostic USB log / emulator memory dump). */
extern volatile uint32_t g7_eeprom_status;
extern volatile uint32_t g7_eeprom_init_rc;
extern volatile uint32_t g7_eeprom_present;
extern volatile uint32_t g7_eeprom_sensor_ok;
extern volatile uint32_t g7_eeprom_sensor_word;
extern volatile uint32_t g7_eeprom_sensor_sentinel;
extern volatile uint32_t g7_eeprom_dump_ok;
extern volatile uint32_t g7_eeprom_dump_len;
extern volatile uint32_t g7_iic_timeouts;
extern uint8_t g7_eeprom_sensor[G7_EEPROM_SENSOR_LEN];
extern uint8_t g7_eeprom_dump_buf[G7_EEPROM_SIZE];

/* Initialize the I2C controller, probe the EEPROM and read the stock sensor
 * record at 0x1840.  Safe to call when no EEPROM is populated. */
void g7_eeprom_boot_read(void);

/* Bounded read of len bytes at 16-bit EEPROM address.  Returns 0 on success,
 * negative on range/bus error.  Never writes. */
int g7_eeprom_read(uint16_t addr, uint8_t *buf, uint16_t len);

/* Layout of our region: 0x1F00..0x1F7F link keys (g7_lkrec.h), 0x1F80 trigger
 * record (g7_trigger.h G7_TRIGREC_ADDR); stock trigger factory cal at
 * 0x1740/0x1760 is read-only.
 * Page write restricted to the areas in g7_eemap.h (0x0C00-0x15FF,
 * 0x1C00-0x1FFF; one 32-byte page, no straddling), with ACK polling and
 * read-back verify. */
int g7_eeprom_write_page(uint16_t addr, const uint8_t *buf, uint16_t len);

/* IMU registers on the same bus (8-bit reg address).  dev = 8-bit address,
 * only 0xD0/0xD2/0xD4/0xD6 accepted (never the EEPROM).  0 ok, -2 refused,
 * -3 NACK/bus error, -4 busy. */
int g7_imu_read(uint8_t dev, uint8_t reg, uint8_t *buf, uint16_t len);
int g7_imu_write(uint8_t dev, uint8_t reg, uint8_t val);

/* Read the whole 8 KiB device into g7_eeprom_dump_buf (on demand).  Returns
 * 0 on success, negative on error; updates g7_eeprom_dump_ok/len. */
int g7_eeprom_dump_all(void);

/* Re-run init + probe + sensor read and log live I2C diagnostics. */
void g7_iic_diag(void);
void g7_iic_baud_console(const char *args);   /* CDC `iic baud [n]` (IMU only) */

#endif /* G7_EEPROM_H */
