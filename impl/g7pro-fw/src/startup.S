/* BR23 / pi32v2 XIP entry at 0x01E000C0 (minimal startup for bring-up). */
.section .startup.text, "ax", @progbits
.globl _start
.type _start, @function
_start:
    cli
    sp = _cpu0_sstack_end
    ssp = _cpu0_sstack_end
    call g7_main
1:
    nop
    goto 1b
.size _start, .-_start
