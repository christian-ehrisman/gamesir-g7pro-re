/* Linker --wrap shims for prebuilt SDK routines that store executable
 * pointers in hardware/RTOS structures.
 *
 * Our SRAM-resident code (.ram_code) is linked at the 25-bit alias
 * 0x02000000 but loaded/executed at physical SRAM 0x00000000. Calls through
 * stored function pointers (FreeRTOS task entry, hardware IRQ vector) must
 * use the physical address, so strip the alias bit when they enter the SDK.
 */
#include <stdint.h>
#include "g7_boot.h"

typedef int32_t g7_base_type_t;

extern void __real_request_irq(uint8_t index, uint8_t priority,
                               void (*handler)(void), uint8_t cpu_id);

/* Bisect #10: table of every request_irq (index, prio, handler). */
volatile uint32_t g7_irq_n;
volatile uint32_t g7_irq_tab[16][2];   /* index|prio<<8|cpu<<16, handler */

void __wrap_request_irq(uint8_t index, uint8_t priority,
                        void (*handler)(void), uint8_t cpu_id)
{
    uintptr_t addr = (uintptr_t)handler;
    if ((addr & 0xFF000000u) == 0x02000000u) {
        addr &= 0x01FFFFFFu;
    }
    if (g7_irq_n < 16u) {
        uint32_t i = g7_irq_n++;
        g7_irq_tab[i][0] = (uint32_t)index | ((uint32_t)priority << 8) |
                           ((uint32_t)cpu_id << 16);
        g7_irq_tab[i][1] = (uint32_t)addr;
    }
    __real_request_irq(index, priority, (void (*)(void))addr, cpu_id);
}

/* ---- Watchdog: app_core-liveness only (see g7_boot.h) ------------------- */
extern void __real_wdt_clear(void);
volatile uint32_t g7_wdt_sdk_clears;

void __wrap_wdt_clear(void)
{
    g7_wdt_sdk_clears++;   /* SDK idle-task feed ignored on purpose */
}

void g7_wdt_kick(void)
{
    __real_wdt_clear();
}

extern g7_base_type_t __real_xTaskCreate(void (*code)(void *),
                                         const char *name,
                                         uint16_t stack_depth,
                                         void *params,
                                         uint32_t priority,
                                         void *created);

static void (*g7_sysevt_real)(void *);
struct g7_task_rec {
    char name[9];
    uint8_t prio;
    int8_t rc;
    uint16_t stack;
};
volatile uint32_t g7_task_n;
struct g7_task_rec g7_task_tab[16];


/* Bisect #10: btctrler task entry trampoline. */
static void (*g7_btctrler_real)(void *);
volatile uint32_t g7_btctrler_entered;

static void g7_btctrler_tramp(void *p)
{
    g7_btctrler_entered++;
    g7_btctrler_real(p);
}

static void g7_sysevt_tramp(void *p)
{
    g7_btmark(G7_BTMARK_SYSEVT_ENTER, (uint32_t)(uintptr_t)g7_sysevt_real);
    g7_sysevt_real(p);
}

g7_base_type_t __wrap_xTaskCreate(void (*code)(void *), const char *name,
                                  uint16_t stack_depth, void *params,
                                  uint32_t priority, void *created)
{
    uintptr_t addr = (uintptr_t)code;
    if ((addr & 0xFF000000u) == 0x02000000u) {
        addr &= 0x01FFFFFFu;
    }
    /* Bisect #4: the sys_event task (prio 7) is entered through a breadcrumb
     * trampoline so a post-reset log shows whether it ever ran. */
    if (name && name[0] == 's' && name[1] == 'y' && name[2] == 's' &&
        name[3] == '_' && name[4] == 'e' && !g7_sysevt_real) {
        g7_sysevt_real = (void (*)(void *))addr;
        addr = (uintptr_t)g7_sysevt_tramp;
    } else if (name && name[0] == 'b' && name[1] == 't' && name[2] == 'c' &&
               name[3] == 't' && name[4] == 'r' && !g7_btctrler_real) {
        g7_btctrler_real = (void (*)(void *))addr;
        addr = (uintptr_t)g7_btctrler_tramp;
    }
    g7_btmark_task(name);
    g7_btmark(G7_BTMARK_TASK_PRE, priority);
    g7_base_type_t rc = __real_xTaskCreate((void (*)(void *))addr, name,
                                           stack_depth, params, priority,
                                           created);
    g7_btmark(G7_BTMARK_TASK_POST, (uint32_t)rc);
    /* Bisect #9: unconditional task-creation table (boot + btstart). */
    if (g7_task_n < 16u) {
        uint32_t i = g7_task_n++;
        for (uint32_t j = 0; j < 8u; j++) {
            char ch = (name && name[j]) ? name[j] : 0;
            g7_task_tab[i].name[j] = ch;
            if (!ch) {
                for (; j < 8u; j++) {
                    g7_task_tab[i].name[j] = 0;
                }
                break;
            }
        }
        g7_task_tab[i].name[8] = 0;
        g7_task_tab[i].prio = (uint8_t)priority;
        g7_task_tab[i].stack = stack_depth;
        g7_task_tab[i].rc = (int8_t)rc;
    }
    return rc;
}

/* ---- syscfg: RAM-only replacement (no SDK flash stack) -------------------
 * The SDK syscfg layer (sdfile_init / syscfg_tools_init -> syscfg_btif_init,
 * syscfg_vm_init, syscfg_file_init) wedges with IRQs off in our slot-B boot,
 * and syscfg_vm_init owns VM erase/defrag/write paths that must never run
 * against the 0xFC000 VM / 0xFE000 BTIF areas.  Those initcalls are skipped
 * and every syscfg_read/syscfg_write (ours and the BT stack's) lands here:
 *   - BTIF items are served read-only from this unit's stock BTIF record
 *     (flash 0xFE000, {crc8, id|len<<12} format, verified against the backup);
 *   - anything else written at runtime (link keys, ...) lives in RAM only.
 * No path here touches flash. */
#define G7_CFG_BT_MAC_ADDR   102u  /* 0x66 */
#define G7_CFG_BT_FRE_OFFSET 110u  /* 0x6e */

static const uint8_t g7_btif_mac[6]  = {0xd3, 0xf3, 0xd8, 0x2f, 0xa6, 0xe7};
static const uint8_t g7_btif_freq[6] = {0x8a, 0x4a, 0x17, 0x00, 0x00, 0x00};

#define G7_RAMCFG_SLOTS 8u
#define G7_RAMCFG_MAX   80u
static struct {
    uint16_t id;
    uint16_t len;
    uint8_t data[G7_RAMCFG_MAX];
} g7_ramcfg[G7_RAMCFG_SLOTS];

volatile uint32_t g7_syscfg_reads;
volatile uint32_t g7_syscfg_writes;
volatile uint32_t g7_syscfg_last_id;

static int g7_copy_out(void *buf, uint16_t len, const uint8_t *src,
                       uint16_t have)
{
    uint16_t n = len < have ? len : have;
    for (uint16_t i = 0; i < n; i++) {
        ((uint8_t *)buf)[i] = src[i];
    }
    return (int)n;
}

int __wrap_syscfg_read(uint16_t item_id, void *buf, uint16_t len)
{
    g7_syscfg_reads++;
    g7_syscfg_last_id = item_id;
    if (!buf || !len) {
        return 0;
    }
    for (uint32_t i = 0; i < G7_RAMCFG_SLOTS; i++) {
        if (g7_ramcfg[i].len && g7_ramcfg[i].id == item_id) {
            return g7_copy_out(buf, len, g7_ramcfg[i].data, g7_ramcfg[i].len);
        }
    }
    if (item_id == G7_CFG_BT_MAC_ADDR) {
        return g7_copy_out(buf, len, g7_btif_mac, sizeof(g7_btif_mac));
    }
    if (item_id == G7_CFG_BT_FRE_OFFSET) {
        return g7_copy_out(buf, len, g7_btif_freq, sizeof(g7_btif_freq));
    }
    return 0;   /* not found */
}

int __wrap_syscfg_write(uint16_t item_id, void *buf, uint16_t len)
{
    g7_syscfg_writes++;
    g7_syscfg_last_id = 0x10000u | item_id;
    if (!buf || !len || len > G7_RAMCFG_MAX) {
        return 0;
    }
    uint32_t slot = G7_RAMCFG_SLOTS;
    for (uint32_t i = 0; i < G7_RAMCFG_SLOTS; i++) {
        if (g7_ramcfg[i].len && g7_ramcfg[i].id == item_id) {
            slot = i;
            break;
        }
        if (!g7_ramcfg[i].len && slot == G7_RAMCFG_SLOTS) {
            slot = i;
        }
    }
    if (slot == G7_RAMCFG_SLOTS) {
        return 0;
    }
    g7_ramcfg[slot].id = item_id;
    g7_ramcfg[slot].len = len;
    for (uint16_t i = 0; i < len; i++) {
        g7_ramcfg[slot].data[i] = ((const uint8_t *)buf)[i];
    }
    return (int)len;
}

/* ---- Flash write/erase traps ---------------------------------------------
 * Nothing in this firmware may erase or program flash at runtime (slot B is
 * written only by the Pico/UBOOT path).  Any SDK call into these entry points
 * records a FLASH_WRITE crash (reti = which entry, rete/rets = first args)
 * and soft-resets before the real routine can run. */
#define G7_FLASH_TRAP(fn, tag)                                              \
    int __wrap_##fn(uint32_t a, uint32_t b, uint32_t c, uint32_t d)          \
    {                                                                        \
        (void)c; (void)d;                                                    \
        g7_crash_reset(G7_CRASH_KIND_FLASH_WRITE, (tag), a, b);              \
    }
G7_FLASH_TRAP(norflash_erase, 0xF1A50001u)
G7_FLASH_TRAP(norflash_write, 0xF1A50002u)
G7_FLASH_TRAP(sfc_erase,      0xF1A50003u)
G7_FLASH_TRAP(sfc_write,      0xF1A50004u)
G7_FLASH_TRAP(vm_write,       0xF1A50005u)

/* ---- Bisect #8b: sys_event_notify probe ----------------------------------
 * Counts every event the SDK posts (all types), with a ring of the last 8:
 * word0 = type | bt.event<<16, word1 = arg.  struct sys_event layout
 * (include_lib/system/event.h): u16 type @0, u8 consumed @2, void *arg @4,
 * union u @8 (bt: u8 event @8, u8 args[7], u32 value @16). */
extern void __real_sys_event_notify(void *e);

volatile uint32_t g7_sev_total;
volatile uint32_t g7_sev_bt;        /* type == SYS_BT_EVENT (0x10) */
volatile uint32_t g7_sev_ring[8][2];
volatile uint32_t g7_sev_seq;

void __wrap_sys_event_notify(void *e)
{
    if (e) {
        const uint8_t *b = (const uint8_t *)e;
        uint32_t type = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
        uint32_t arg = *(const uint32_t *)(b + 4);
        g7_sev_total++;
        if (type == 0x10u) {
            g7_sev_bt++;
        }
        uint32_t k = g7_sev_seq++ & 7u;
        g7_sev_ring[k][0] = type | ((uint32_t)b[8] << 16);
        g7_sev_ring[k][1] = arg;
    }
    __real_sys_event_notify(e);
}

/* ---- Bisect #9: os_taskq_post_type probe ---------------------------------
 * Inter-task delivery used by sys_timer_task (timer callbacks), sys_event and
 * the BT stack.  Ring of the last 8 posts: first 4 name chars, type, rc. */
extern int __real_os_taskq_post_type(const char *name, int type, int argc,
                                     int *argv);
volatile uint32_t g7_tq_total;
volatile uint32_t g7_tq_fail;
volatile uint32_t g7_tq_seq;
volatile uint32_t g7_tq_ring[8][3];

int __wrap_os_taskq_post_type(const char *name, int type, int argc, int *argv)
{
    int rc = __real_os_taskq_post_type(name, type, argc, argv);
    uint32_t n4 = 0;
    if ((uintptr_t)name > 0x100u) {
        for (int i = 0; i < 4 && name[i]; i++) {
            n4 |= (uint32_t)(uint8_t)name[i] << (8 * i);
        }
    } else {
        n4 = (uint32_t)(uintptr_t)name;   /* OS_TASK_SELF/FATHER */
    }
    g7_tq_total++;
    if (rc != 0) {
        g7_tq_fail++;
    }
    uint32_t k = g7_tq_seq++ & 7u;
    g7_tq_ring[k][0] = n4;
    g7_tq_ring[k][1] = (uint32_t)type | ((uint32_t)(argc & 0xff) << 24);
    g7_tq_ring[k][2] = (uint32_t)rc;
    return rc;
}

/* ---- Bisect #10: os_taskq_pend probe (per task: btctrler / btstack) ------
 * btctrler_task = hci_controller_init(); for (;;) os_taskq_pend(...).  If
 * it never pends, hci_controller_init() is where it is stuck. */
extern int __real_os_taskq_pend(const char *fmt, int *argv, int argc);
extern const char *os_current_task(void);
volatile uint32_t g7_pend_in[2];    /* [0] btctrler, [1] btstack */
volatile uint32_t g7_pend_out[2];
volatile uint32_t g7_pend_last_msg[2];

int __wrap_os_taskq_pend(const char *fmt, int *argv, int argc)
{
    const char *n = os_current_task();
    int k = -1;
    if (n && n[0] == 'b' && n[1] == 't') {
        if (n[2] == 'c') {
            k = 0;
        } else if (n[2] == 's') {
            k = 1;
        }
    }
    if (k >= 0) {
        g7_pend_in[k]++;
    }
    int rc = __real_os_taskq_pend(fmt, argv, argc);
    if (k >= 0) {
        g7_pend_out[k]++;
        g7_pend_last_msg[k] = argv ? (uint32_t)argv[0] : 0u;
    }
    return rc;
}

/* ---- Pairing database: RAM-only (no SDK cfg-file layer) ------------------
 * btstack_task_init -> restore_remote_device_info_opt -> get_last_database ->
 * db ops -> db_file_read -> rw_cfg_file_open blocks forever on a mutex that
 * only syscfg_file_init (skipped platform initcall, flash FS) creates (proved
 * by `tstack btstack`, image #11).  --wrap of get_last_database/put_database/
 * db_file_open does not redirect (same LTO module); the cut point that works
 * is os_mutex_pend/post (image #12 -> BT_STATUS_INIT_OK, discoverable). */

/* A never-created OS_MUTEX (FreeRTOS StaticSemaphore_t) is all-zero: once
 * created its event lists hold non-zero self-pointers.  The VM layer's mutex
 * (vm_mutex_enter/exit, used by rw_cfg_file_* / vm_read / _vm_write) is only
 * created by the skipped syscfg_vm_init, so pending on it blocks forever.
 * Treat pend/post on an uncreated mutex as a counted no-op. */
#define G7_OS_MUTEX_PROBE_BYTES 64u
extern int __real_os_mutex_pend(void *m, int timeout);
extern int __real_os_mutex_post(void *m);
volatile uint32_t g7_mutex_nocreate;
volatile uint32_t g7_mutex_nocreate_last;

static int g7_mutex_uncreated(const void *m)
{
    const uint8_t *p = (const uint8_t *)m;
    if (!p) {
        return 0;
    }
    for (uint32_t i = 0; i < G7_OS_MUTEX_PROBE_BYTES; i++) {
        if (p[i]) {
            return 0;
        }
    }
    return 1;
}

int __wrap_os_mutex_pend(void *m, int timeout)
{
    if (g7_mutex_uncreated(m)) {
        g7_mutex_nocreate++;
        g7_mutex_nocreate_last = (uint32_t)(uintptr_t)m;
        return 0;
    }
    return __real_os_mutex_pend(m, timeout);
}

int __wrap_os_mutex_post(void *m)
{
    if (g7_mutex_uncreated(m)) {
        return 0;
    }
    return __real_os_mutex_post(m);
}

/* ---- BR/EDR link-key store (RAM table, persisted to EEPROM) --------------
 * get/put/delete_link_key normally go through get_database/put_database ->
 * db_file_write -> _vm_write -> sfc_write (FLASH_WRITE trap).  Pairings live
 * in this RAM table (bisect #13) and are persisted as g7_lkrec pages in the
 * 24C64 region 0x1F00..0x1F7F (never flash).  Signatures from the shipped
 * lib disassembly: get(addr r0, key_out r1, id r2) -> 1 if found;
 * put(addr, key, id); delete(addr, id).  put/delete run in the btstack task
 * and only mark slots dirty; g7_lk_persist() (app_core) does the I2C work. */
#include "g7_lkrec.h"
#include "g7_eeprom.h"
#include "g7_hostsel.h"
extern void local_irq_disable(void);
extern void local_irq_enable(void);

#define G7_LK_SLOTS G7_LKREC_SLOTS
/* role last: g7_bt.c views the prefix {used,id,addr,key} for `bt`. */
struct g7_lk_rec { uint8_t used, id, addr[6], key[16], role; };
struct g7_lk_rec g7_lk_tab[G7_LK_SLOTS];
static uint32_t g7_lk_seq[G7_LK_SLOTS];
static uint32_t g7_lk_seq_max;
volatile uint32_t g7_lk_gets, g7_lk_hits, g7_lk_puts, g7_lk_dels;
/* put_link_key calls with an all-zero key, ignored (see __wrap_put_link_key). */
volatile uint32_t g7_lk_zero_puts;
volatile uint32_t g7_lk_dirty, g7_lk_loaded, g7_lk_load_rc, g7_lk_saves, g7_lk_save_errs;
volatile int32_t g7_lk_save_last_rc;
/* Role new pairings get and reconnects page (mode switch, notes/21). */
static volatile uint8_t g7_lk_role_now = G7_LKREC_ROLE_HOST;

void g7_lk_set_role(uint8_t role)
{
    g7_lk_role_now = role;
}

uint8_t g7_lk_get_role(void)
{
    return g7_lk_role_now;
}

static void g7_lk_cpy(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n--) { *d++ = *s++; }
}

static int g7_lk_key_zero(const uint8_t *k)
{
    uint8_t o = 0;
    for (uint32_t i = 0; i < 16; i++) {
        o |= k[i];
    }
    return o == 0;
}

static int g7_lk_find(const uint8_t *addr, uint8_t id)
{
    for (uint32_t i = 0; i < G7_LK_SLOTS; i++) {
        const uint8_t *a = g7_lk_tab[i].addr;
        if (g7_lk_tab[i].used && g7_lk_tab[i].id == id &&
            a[0] == addr[0] && a[1] == addr[1] && a[2] == addr[2] &&
            a[3] == addr[3] && a[4] == addr[4] && a[5] == addr[5]) {
            return (int)i;
        }
    }
    return -1;
}

int __wrap_get_link_key(uint8_t *addr, uint8_t *key_out, uint8_t id)
{
    g7_lk_gets++;
    int i = addr ? g7_lk_find(addr, id) : -1;
    if (i < 0 || g7_lk_key_zero(g7_lk_tab[i].key)) {
        return 0; /* the lib also treats an all-zero key as "no key" */
    }
    g7_lk_hits++;
    if (key_out) {
        g7_lk_cpy(key_out, g7_lk_tab[i].key, 16);
    }
    return 1;
}

void __wrap_put_link_key(uint8_t *addr, uint8_t *key, uint8_t id)
{
    g7_lk_puts++;
    if (!addr || !key) {
        return;
    }
    /* handle_remote_dev_type (lib, 0x1e1411e) stores 16 zero bytes for a
     * JieLi-type peer whenever get_database finds no record, which with the
     * lib database stubbed out is always: that overwrote the dongle's real
     * key, so reconnect after a dongle replug failed auth (reason 05,
     * dongle-side report 2026-12-23).  A zero key is never a real key. */
    if (g7_lk_key_zero(key)) {
        g7_lk_zero_puts++;
        return;
    }
    int i = g7_lk_find(addr, id);
    if (i < 0) {
        for (uint32_t j = 0; j < G7_LK_SLOTS; j++) {
            if (!g7_lk_tab[j].used) { i = (int)j; break; }
        }
    }
    if (i < 0) {
        /* Full: evict the oldest pairing. */
        i = 0;
        for (uint32_t j = 1; j < G7_LK_SLOTS; j++) {
            if (g7_lk_seq[j] < g7_lk_seq[i]) { i = (int)j; }
        }
    }
    local_irq_disable();
    g7_lk_tab[i].used = 1;
    g7_lk_tab[i].id = id;
    g7_lk_tab[i].role = g7_lk_role_now;
    g7_lk_cpy(g7_lk_tab[i].addr, addr, 6);
    g7_lk_cpy(g7_lk_tab[i].key, key, 16);
    if (g7_lk_seq_max < G7_LKREC_SEQ_MAX) {
        g7_lk_seq_max++;
    }
    g7_lk_seq[i] = g7_lk_seq_max;
    g7_lk_dirty |= 1u << i;
    local_irq_enable();
}

void __wrap_delete_link_key(uint8_t *addr, uint8_t id)
{
    g7_lk_dels++;
    int i = addr ? g7_lk_find(addr, id) : -1;
    if (i >= 0) {
        local_irq_disable();
        g7_lk_tab[i].used = 0;
        g7_lk_dirty |= 1u << i;
        local_irq_enable();
    }
}

/* Slot of the newest pairing with the current role, or -1. */
static int g7_lk_pick(void)
{
    uint8_t used[G7_LK_SLOTS], role[G7_LK_SLOTS];
    for (uint32_t i = 0; i < G7_LK_SLOTS; i++) {
        used[i] = g7_lk_tab[i].used;
        role[i] = g7_lk_tab[i].role;
    }
    return g7_hostsel_pick(used, role, g7_lk_seq, G7_LK_SLOTS, g7_lk_role_now);
}

/* Address of the most recently paired host of the current role, for
 * reconnect (a host of the other role is never paged). */
int g7_lk_last_addr(uint8_t out[6])
{
    int i = g7_lk_pick();
    if (i < 0) {
        return 0;
    }
    g7_lk_cpy(out, g7_lk_tab[i].addr, 6);
    return 1;
}

/* Role of a paired address (any id), or -1 when not paired. */
int g7_lk_role_of(const uint8_t addr[6])
{
    for (uint32_t i = 0; i < G7_LK_SLOTS; i++) {
        const uint8_t *a = g7_lk_tab[i].addr;
        if (g7_lk_tab[i].used && a[0] == addr[0] && a[1] == addr[1] &&
            a[2] == addr[2] && a[3] == addr[3] && a[4] == addr[4] && a[5] == addr[5]) {
            return g7_lk_tab[i].role;
        }
    }
    return -1;
}

/* Diagnostics: slot i -> role, seq, used; returns 0 for a bad index. */
int g7_lk_slot_info(uint32_t i, uint8_t *used, uint8_t *role, uint32_t *seq)
{
    if (i >= G7_LK_SLOTS) {
        return 0;
    }
    *used = g7_lk_tab[i].used;
    *role = g7_lk_tab[i].role;
    *seq = g7_lk_seq[i];
    return 1;
}

/* Load persisted pairings (call before btstack_init).  Returns the number
 * of valid records; corrupt pages are ignored (and rewritten on next put). */
int g7_lk_load(void)
{
    uint8_t buf[G7_LKREC_SLOTS * G7_LKREC_SIZE];
    int rc = g7_eeprom_read(G7_LKREC_REGION_BASE, buf, sizeof(buf));
    g7_lk_load_rc = (uint32_t)rc;
    if (rc != 0) {
        return rc;
    }
    int n = 0;
    for (uint32_t i = 0; i < G7_LK_SLOTS; i++) {
        g7_lkrec_t r;
        if (g7_lkrec_decode(&buf[i * G7_LKREC_SIZE], &r) == 1 && !g7_lk_key_zero(r.key)) {
            g7_lk_tab[i].used = 1;
            g7_lk_tab[i].id = r.id;
            g7_lk_tab[i].role = r.role;
            g7_lk_cpy(g7_lk_tab[i].addr, r.addr, 6);
            g7_lk_cpy(g7_lk_tab[i].key, r.key, 16);
            g7_lk_seq[i] = r.seq;
            if (r.seq > g7_lk_seq_max) {
                g7_lk_seq_max = r.seq;
            }
            n++;
        }
    }
    g7_lk_loaded = (uint32_t)n;
    return n;
}

/* Write dirty slots to EEPROM (app_core task context only). */
void g7_lk_persist(void)
{
    for (uint32_t i = 0; i < G7_LK_SLOTS; i++) {
        if (!(g7_lk_dirty & (1u << i))) {
            continue;
        }
        uint8_t page[G7_LKREC_SIZE];
        local_irq_disable();
        g7_lk_dirty &= ~(1u << i);
        if (g7_lk_tab[i].used) {
            g7_lkrec_t r;
            r.id = g7_lk_tab[i].id;
            r.role = g7_lk_tab[i].role;
            g7_lk_cpy(r.addr, g7_lk_tab[i].addr, 6);
            g7_lk_cpy(r.key, g7_lk_tab[i].key, 16);
            r.seq = g7_lk_seq[i];
            local_irq_enable();
            g7_lkrec_encode(&r, page);
        } else {
            local_irq_enable();
            for (uint32_t k = 0; k < G7_LKREC_SIZE; k++) {
                page[k] = 0xFFu;
            }
        }
        int rc = g7_eeprom_write_page(g7_lkrec_slot_addr(i), page, G7_LKREC_SIZE);
        g7_lk_save_last_rc = rc;
        if (rc == 0) {
            g7_lk_saves++;
        } else {
            g7_lk_save_errs++;
            local_irq_disable();
            g7_lk_dirty |= 1u << i; /* retry on a later poll */
            local_irq_enable();
            return;
        }
    }
}
