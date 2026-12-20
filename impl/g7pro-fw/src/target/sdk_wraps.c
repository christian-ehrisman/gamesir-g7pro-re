/* Linker --wrap shims for prebuilt SDK routines that store executable
 * pointers in hardware/RTOS structures.
 *
 * Our SRAM-resident code (.ram_code) is linked at the 25-bit alias
 * 0x02000000 but loaded/executed at physical SRAM 0x00000000. Calls through
 * stored function pointers (FreeRTOS task entry, hardware IRQ vector) must
 * use the physical address, so strip the alias bit when they enter the SDK.
 */
#include <stdint.h>

typedef int32_t g7_base_type_t;

extern void __real_request_irq(uint8_t index, uint8_t priority,
                               void (*handler)(void), uint8_t cpu_id);

void __wrap_request_irq(uint8_t index, uint8_t priority,
                        void (*handler)(void), uint8_t cpu_id)
{
    uintptr_t addr = (uintptr_t)handler;
    if ((addr & 0xFF000000u) == 0x02000000u) {
        addr &= 0x01FFFFFFu;
    }
    __real_request_irq(index, priority, (void (*)(void))addr, cpu_id);
}

extern g7_base_type_t __real_xTaskCreate(void (*code)(void *),
                                         const char *name,
                                         uint16_t stack_depth,
                                         void *params,
                                         uint32_t priority,
                                         void *created);

g7_base_type_t __wrap_xTaskCreate(void (*code)(void *), const char *name,
                                  uint16_t stack_depth, void *params,
                                  uint32_t priority, void *created)
{
    uintptr_t addr = (uintptr_t)code;
    if ((addr & 0xFF000000u) == 0x02000000u) {
        addr &= 0x01FFFFFFu;
    }
    return __real_xTaskCreate((void (*)(void *))addr, name, stack_depth,
                              params, priority, created);
}
