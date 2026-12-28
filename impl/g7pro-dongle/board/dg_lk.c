/* dg_lk.c: our own copy of the pairing key (syscfg id DG_LK_ID). Reason: the
 * first reconnect after a power cycle failed authentication (reason 05,
 * 2026-12-23) although both sides had just paired. Copied from the library
 * once a new pairing works; at start-up compared with the library's, and put
 * back if that is missing or different. Library prototypes, from its
 * disassembly: get(addr, key_out, index) -> 1 found; put(addr, key, index).
 * (--wrap does not work on it with this linker.) Keys are never logged, only a
 * 16-bit check of them. */
#include "app_config.h"
#include "system/includes.h"
#include "user_cfg_id.h"
#include "gp_log.h"
#include "dongle.h"

#define DG_LK_ID            51              /* syscfg user id, next to 48 (address) and 50 (bond) */
#define DG_LK_MAGIC         0x4B

extern int get_link_key(u8 *addr, u8 *key, u8 id);
extern void put_link_key(u8 *addr, u8 *key, u8 id);

static u16 dg_lk_check(const u8 *k)
{
    u32 h = 0x811C9DC5u;
    for (int i = 0; i < 16; i++) {
        h = (h ^ k[i]) * 16777619u;
    }
    return (u16)(h ^ (h >> 16));
}

static int dg_lk_load(const u8 *addr, u8 *key)
{
    u8 r[23];
    if (syscfg_read(DG_LK_ID, r, sizeof(r)) != sizeof(r) || r[0] != DG_LK_MAGIC || memcmp(r + 1, addr, 6)) {
        return 0;
    }
    memcpy(key, r + 7, 16);
    return 1;
}

void dg_lk_forget(void)
{
    u8 r[23] = {0};
    syscfg_write(DG_LK_ID, r, sizeof(r));
}

static int dg_lk_lib(const char *when, u8 *addr, u8 *key)
{
    int found = 0;
    u8 k[16];
    for (u8 id = 0; id < 3; id++) {
        memset(k, 0, sizeof(k));
        if (get_link_key(addr, k, id)) {
            gp_log("lk: %s: library index %u has key %04x", when, id, dg_lk_check(k));
            if (!found) {
                memcpy(key, k, 16);
                found = 1;
            }
        }
    }
    if (!found) {
        gp_log("lk: %s: the library has no key", when);
    }
    return found;
}

/* A new pairing works (reports arrive): keep its key. */
void dg_lk_save(u8 *addr)
{
    u8 r[23] = { DG_LK_MAGIC };
    if (!dg_lk_lib("paired", addr, r + 7)) {
        return;
    }
    memcpy(r + 1, addr, 6);
    int n = syscfg_write(DG_LK_ID, r, sizeof(r));
    gp_log("lk: copy %04x %s", dg_lk_check(r + 7), n == sizeof(r) ? "saved" : "NOT SAVED");
}

/* Stack up, before anything can connect. */
void dg_lk_restore(u8 *addr)
{
    u8 lib[16], own[16];
    int l = dg_lk_lib("start", addr, lib);
    if (!dg_lk_load(addr, own)) {
        gp_log("lk: start: no copy of ours");
    } else if (!l || memcmp(lib, own, 16)) {
        gp_log("lk: start: ours is %04x: put back", dg_lk_check(own));
        put_link_key(addr, own, 0);
        dg_lk_lib("put back", addr, lib);
    } else {
        gp_log("lk: start: ours is the same");
    }
}
