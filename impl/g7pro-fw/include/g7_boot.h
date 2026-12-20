#ifndef G7_BOOT_H
#define G7_BOOT_H

#include <stdint.h>

/* ISP / UBOOT request reasons (g7_isp_reason). */
#define G7_ISP_REASON_NONE       0u
#define G7_ISP_REASON_COMBO      1u
#define G7_ISP_REASON_CRASH_LOOP 2u
#define G7_ISP_REASON_BOOT_CMD   3u

extern volatile uint32_t g7_isp_reason;

/* Set the reason marker and reset into the MaskROM USB UBOOT
 * (4c4a:2342).  Does not return. */
void g7_request_isp(uint32_t reason);

#endif /* G7_BOOT_H */
