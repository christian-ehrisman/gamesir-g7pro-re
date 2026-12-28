#ifndef G7_LOG_H
#define G7_LOG_H

#include <stdint.h>

/* USB CDC debug log ring + command console (Stage-1 bring-up). */

#define G7_LOG_SIZE 4096u
/* One formatted line.  Kept <= 96 B so the stack-local formatting buffer
 * stays under the 128-byte offset limit of the pi32emu interpreter (larger
 * sp-relative accesses are decoder-only "derived" forms with no semantics). */
#define G7_LOG_LINE 96u

/* Exported diagnostics for the emulator smoke test / memory dump. */
extern uint8_t g7_log_ring[G7_LOG_SIZE];
extern volatile uint32_t g7_log_head;
extern volatile uint32_t g7_log_tail;
extern volatile uint32_t g7_log_dropped;
extern volatile uint32_t g7_log_task_created;
extern volatile uint32_t g7_log_task_rc;
extern volatile uint32_t g7_log_task_ticks;
extern volatile uint32_t g7_log_flush_calls;
extern volatile uint32_t g7_log_rx;

/* Queue a timestamped line (printf-style; CRLF appended, truncated to
 * G7_LOG_LINE bytes).  Safe to call before USB is up / from any task. */
void g7_log(const char *fmt, ...);

/* Attach the USB CDC RX callback and start the log flush task (falls back
 * to a sys_timer if task creation fails). */
void g7_log_init(void);

/* Console-health monitor (notes/18 "console jam"): call every app_core loop.
 * RAM reads only; records a stalled log task (with its stack) or a stuck
 * CDC IN endpoint, and logs the record once output flows again.  CDC
 * `usbdiag` prints the live state and the last record. */
void g7_log_watch(void);

#endif /* G7_LOG_H */
