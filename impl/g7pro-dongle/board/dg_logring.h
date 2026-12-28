/* dg_logring.h: core/gp_log.c's ring, moved to RAM that startup does not clear
 * (build.py patches gp_log.c to use it; board_dongle.c checks it at boot). */
#ifndef DG_LOGRING_H
#define DG_LOGRING_H
#define GP_LOG_SIZE     4096            /* power of two */
extern u8 gp_log_ring[GP_LOG_SIZE];
extern volatile u32 gp_log_head, gp_log_tail;
#endif
