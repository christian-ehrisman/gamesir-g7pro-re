/* Minimal BR23 C runtime init for the SDK-backed G7 Pro firmware.
 *
 * Copies the SRAM-resident code (.ram_code, linked at 0x02000000) to physical
 * SRAM 0x00000000, copies .data from its XIP load address, zeroes .bss/.bss1,
 * captures the UBOOT boot_info pointer and enters main().
 */
#include <stdint.h>

extern uint32_t _ram_code_lma[];
extern uint32_t _ram_code_size[];
extern uint32_t _data_lma[];
extern uint32_t _data_vma[];
extern uint32_t _data_end[];
extern uint32_t _bss_start[];
extern uint32_t _bss_end[];
extern uint32_t _bss1_start[];
extern uint32_t _bss1_end[];

extern void boot_info_init(void *arg);
extern int main(void);

volatile uint32_t g7_uboot_arg;

void g7_crt_entry(uint32_t boot_arg)
{
    volatile uint32_t *ram_dst = (volatile uint32_t *)0x00000000u;
    const uint32_t *ram_src = _ram_code_lma;
    uint32_t ram_words = ((uint32_t)(uintptr_t)_ram_code_size) >> 2;
    for (uint32_t i = 0; i < ram_words; i++) {
        ram_dst[i] = ram_src[i];
    }

    volatile uint32_t *d = _data_vma;
    const uint32_t *s = _data_lma;
    while (d < _data_end) {
        *d++ = *s++;
    }

    volatile uint32_t *b = _bss_start;
    while (b < _bss_end) {
        *b++ = 0u;
    }

    volatile uint32_t *b1 = _bss1_start;
    while (b1 < _bss1_end) {
        *b1++ = 0u;
    }

    g7_uboot_arg = boot_arg;
    if (boot_arg != 0u) {
        boot_info_init((void *)(uintptr_t)boot_arg);
    }

    (void)main();
    for (;;) {
        __asm__ volatile("nop");
    }
}
