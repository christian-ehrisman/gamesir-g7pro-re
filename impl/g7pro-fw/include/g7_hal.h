#ifndef G7_HAL_H
#define G7_HAL_H

#include <stddef.h>
#include <stdint.h>

/* Board/transport boundary. Host tests substitute tests/fake_hal.c; the
 * target build uses src/hal_target.c (later backed by the JieLi SDK). */

typedef struct {
    uint32_t buttons;   /* G7_BTN_* bitmask */
    int16_t  lx, ly;    /* left stick, -2048..2047 or raw ADC */
    int16_t  rx, ry;    /* right stick */
    uint8_t  lt, rt;    /* triggers, 0..255 */
} g7_input_t;

uint32_t g7_hal_time_ms(void);
void     g7_hal_read_input(g7_input_t *out);
int      g7_hal_store_read(uint8_t id, void *buf, size_t len);
int      g7_hal_store_write(uint8_t id, const void *buf, size_t len);
void     g7_hal_log(const char *msg);

#endif
