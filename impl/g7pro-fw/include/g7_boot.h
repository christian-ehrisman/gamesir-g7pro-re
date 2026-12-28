#ifndef G7_BOOT_H
#define G7_BOOT_H

#include <stdint.h>

/* ISP / UBOOT request reasons (g7_isp_reason). */
#define G7_ISP_REASON_NONE       0u
#define G7_ISP_REASON_COMBO      1u
#define G7_ISP_REASON_CRASH_LOOP 2u
#define G7_ISP_REASON_BOOT_CMD   3u

/* Crash breadcrumb kinds saved in .g7_noinit before a soft reset. */
#define G7_CRASH_KIND_IRQ        1u
#define G7_CRASH_KIND_ASSERT     2u
#define G7_CRASH_KIND_FLASH_WRITE 3u  /* trapped SDK flash erase/write */

extern volatile uint32_t g7_isp_reason;

/* Set the reason marker and reset into the MaskROM USB UBOOT
 * (4c4a:2342).  Does not return. */
void g7_request_isp(uint32_t reason);

/* Save crash kind + reti/rete/rets + g7_bt_step into .g7_noinit and finish
 * with a PWR_CON soft reset (never spin with D+ up).  Does not return. */
void g7_crash_reset(uint32_t kind, uint32_t reti, uint32_t rete,
                    uint32_t rets) __attribute__((noreturn));

/* btstart bring-up breadcrumbs kept in .g7_noinit so they survive the
 * watchdog/soft reset that ends a hang; printed and cleared at next boot. */
#define G7_BTMARK_WDT_ARMED      (1u << 0)
#define G7_BTMARK_INITCALL_PRE   (1u << 1)
#define G7_BTMARK_INITCALL_POST  (1u << 2)
#define G7_BTMARK_TASK_PRE       (1u << 3)
#define G7_BTMARK_TASK_POST      (1u << 4)
#define G7_BTMARK_SYSEVT_ENTER   (1u << 5)
#define G7_BTMARK_START_RETURN   (1u << 6)
#define G7_BTMARK_STEP           (1u << 7)

void g7_btmark(uint32_t bit, uint32_t val);
void g7_btmark_task(const char *name);

/* Hardware watchdog feed.  The WDT (4 s) runs from the end of setup_arch and
 * is a liveness check of the app_core loop only: SDK wdt_clear() calls (e.g.
 * FreeRTOS prvIdleTask) are wrapped to a no-op in sdk_wraps.c, so a blocked or
 * IRQs-off app_core resets and feeds the G7_GUARD_LIMIT crash-loop guard. */
void g7_wdt_kick(void);

#endif /* G7_BOOT_H */
