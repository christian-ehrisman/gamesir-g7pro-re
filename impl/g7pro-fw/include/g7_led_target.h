#ifndef G7_LED_TARGET_H
#define G7_LED_TARGET_H

#include <stdint.h>

/* RGB chain on SPI1/PC5 (src/target/g7_led_target.c). */
/* app_core loop: status frame (bt = G7_LED_BT_*) and pending sends. */
void g7_led_tick(uint32_t now_ms, int bt);
/* Feedback event (G7_LED_EV_*) on the ring pixels in mask. */
void g7_led_event_now(int ev, uint8_t mask, uint32_t now_ms);
void g7_led_set(int i, uint8_t r, uint8_t g, uint8_t b);
void g7_led_fill(uint8_t r, uint8_t g, uint8_t b);
void g7_led_console(const char *args);
/* G7_LED_PWR_* overlay for the status ring (g7_power). */
void g7_led_power(int pwr);
/* Power-off: send an all-dark frame now (bounded waits), whatever the mode. */
void g7_led_off_now(void);

#endif
