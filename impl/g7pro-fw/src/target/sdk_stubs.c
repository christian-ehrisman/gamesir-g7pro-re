/* Minimal definitions for SDK routines whose stock implementation lives in
 * app-level modules we do not link yet (fw-AC63_BT_SDK apps/hid/modules and
 * cpu/br23/setup.c, Apache-2.0).
 *
 *  - app_load_common_code(): hook called by the SDK startup after .bss/.data
 *    setup (the SDK has a code-bank loader; we link a single code region).
 *  - update_result_get(): update module status (UPDATA_NON = 0).
 *  - __BT_UPDATA_JUMP: RAM-resident jump-to-maskrom stub in the SDK's
 *    startup.S.o; providing it here keeps the SDK startup object (and its
 *    _start/exception_irq_handler) out of the link.  It is called from
 *    btctrler.a(bredr_frame.c.o) only when a BT firmware-update jump is
 *    requested, which this firmware never does yet.
 *  - log_print(): strong no-op override of the SDK's weak debug logger.
 *    system.a's implementation manages a mutex and can re-enable IRQs; with
 *    log_early_init() disabled it must never run from USB/BT ISRs.
 */
#include <stdint.h>

void app_load_common_code(void)
{
}

void log_print(int level, const char *tag, const char *format, ...)
{
    (void)level;
    (void)tag;
    (void)format;
}

/* apps/common/device/usb/device/user_setup.c calls this efuse hook to decide
 * whether to report the probed USB host type.  We do not use host-type
 * quirks in Stage 1; return "disabled". */
int efuse_get_host_type_check_en(void)
{
    return 0;
}

uint16_t update_result_get(void)
{
    return 0u; /* UPDATA_NON */
}

void __BT_UPDATA_JUMP(void)
{
    for (;;) {
        __asm__ volatile("nop");
    }
}

/* Weak hook called from btstack_task.c when the link has a profile loop
 * implementation (normally supplied by the app; unused in our link because
 * we do not call btstack_init yet).  Without any definition the weak
 * undefined symbol resolves to address 0, which is out of branch range from
 * code0. */
__attribute__((weak)) void ble_profile_loop(void)
{
}
