/* GameSir G7 Pro / BR23 XIP entry at 0x01E000C0.
 *
 * Based on the JieLi BR23 boot contract (docs/notes/07 §4):
 *  - disable interrupts
 *  - preserve the UBOOT boot_info pointer passed in r0
 *  - move sp/ssp to the dedicated supervisor stack
 *  - clear icfg[9:8] (interrupt/pipeline state left by UBOOT)
 *  - call the C runtime init
 */
.section .startup.text, "ax", @progbits
.globl _start
.type _start, @function
_start:
    cli
    r4 = r0
    sp = _cpu0_sstack_end
    ssp = _cpu0_sstack_end
    r2 = icfg
    r2 = r2 & 0xFFFFFCFF
    icfg = r2
    r0 = r4
    call g7_crt_entry
1:
    nop
    goto 1b
.size _start, .-_start
