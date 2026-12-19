#include "g7_hal.h"

/* Placeholder target HAL; replace with the JieLi SDK-backed board layer. */

uint32_t g7_hal_time_ms(void)
{
    return 0;
}

void g7_hal_read_input(g7_input_t *out)
{
    out->buttons = 0;
    out->lx = out->ly = out->rx = out->ry = 0;
    out->lt = out->rt = 0;
}

int g7_hal_store_read(uint8_t id, void *buf, size_t len)
{
    (void)id; (void)buf; (void)len;
    return -1;
}

int g7_hal_store_write(uint8_t id, const void *buf, size_t len)
{
    (void)id; (void)buf; (void)len;
    return -1;
}

void g7_hal_log(const char *msg)
{
    (void)msg;
}
