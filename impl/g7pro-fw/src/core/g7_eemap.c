/* EEPROM write areas: see include/g7_eemap.h. */
#include "g7_eemap.h"

static int inside(uint32_t a, uint32_t end_excl, uint32_t base, uint32_t end)
{
    return a >= base && end_excl <= end;
}

int g7_ee_write_allowed(uint16_t addr, uint16_t len)
{
    uint32_t a = addr;
    uint32_t e = a + len;
    if (len == 0u || len > G7_EE_PAGE) {
        return 0;
    }
    if ((a / G7_EE_PAGE) != ((e - 1u) / G7_EE_PAGE)) {
        return 0;
    }
    return inside(a, e, G7_EE_CFG_A_BASE, G7_EE_CFG_A_END) ||
           inside(a, e, G7_EE_CFG_B_BASE, G7_EE_CFG_B_END) ||
           inside(a, e, G7_EE_OURS_BASE, G7_EE_OURS_END);
}

uint16_t g7_ee_cfg_addr(uint16_t off)
{
    if (off < G7_EE_CFG_A_SIZE) {
        return (uint16_t)(G7_EE_CFG_A_BASE + off);
    }
    if (off < G7_EE_CFG_SIZE) {
        return (uint16_t)(G7_EE_CFG_B_BASE + (off - G7_EE_CFG_A_SIZE));
    }
    return 0xFFFFu;
}
