#include <stdio.h>
#include <string.h>
#include "g7_remap.h"
#include "g7_eemap.h"
#include "g7_lkrec.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- blob builder ---- */
static uint8_t blob[4096];
static unsigned blen;
static unsigned prof_cnt_off;

static void b_begin(uint8_t nprof, uint8_t defprof)
{
    memset(blob, 0, sizeof blob);
    blob[0] = 'G'; blob[1] = 'C'; blob[2] = 1; blob[3] = nprof;
    blob[8] = defprof;
    blen = G7_CFG_HDR;
}

static void b_profile(const uint8_t trig[4], const uint8_t mode[4], int full_l0)
{
    memcpy(blob + blen, trig, 4);
    memcpy(blob + blen + 4, mode, 4);
    prof_cnt_off = blen + 8;
    blob[prof_cnt_off] = 0;
    blob[prof_cnt_off + 1] = 0;
    blen += G7_CFG_PROF_HDR;
    if (full_l0) {
        for (unsigned i = 0; i < G7_BTN_COUNT; i++) {
            uint8_t *q = blob + blen;
            q[0] = 0; q[1] = (uint8_t)i; q[2] = G7_ACT_TAP; q[3] = G7_RK_PAD; q[4] = (uint8_t)i; q[5] = 0;
            blen += G7_CFG_ENTRY;
            blob[prof_cnt_off]++;
        }
    }
}

static void b_entry(uint8_t layer, uint8_t input, uint8_t act, uint8_t kind, uint16_t code)
{
    /* Replace an existing (layer, input, act) entry, else append. */
    unsigned n = (unsigned)(blob[prof_cnt_off] | (blob[prof_cnt_off + 1] << 8));
    uint8_t *e = blob + prof_cnt_off + 2;
    for (unsigned j = 0; j < n; j++, e += G7_CFG_ENTRY) {
        if (e[0] == layer && e[1] == input && (e[2] & 3u) == (act & 3u)) {
            e[2] = act; e[3] = kind; e[4] = (uint8_t)code; e[5] = (uint8_t)(code >> 8);
            return;
        }
    }
    uint8_t *q = blob + blen;
    q[0] = layer; q[1] = input; q[2] = act; q[3] = kind; q[4] = (uint8_t)code; q[5] = (uint8_t)(code >> 8);
    blen += G7_CFG_ENTRY;
    n++;
    blob[prof_cnt_off] = (uint8_t)n;
    blob[prof_cnt_off + 1] = (uint8_t)(n >> 8);
}

static void b_end(void)
{
    blob[4] = (uint8_t)blen; blob[5] = (uint8_t)(blen >> 8);
    uint16_t crc = g7_lkrec_crc16(blob + 8, blen - 8u);
    blob[6] = (uint8_t)crc; blob[7] = (uint8_t)(crc >> 8);
}

static const uint8_t NOTRIG[4] = {0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t HOLD4[4] = {0, 0, 0, 0};

/* ---- runtime helpers ---- */
static g7_remap_t R;
static g7_input_t IN;
static g7_output_t OUT;
static uint32_t T;

static void load(unsigned idx)
{
    CHECK(g7_cfg_compile(blob, blen, idx, &R.prof) == 0);
    g7_remap_init(&R);
    memset(&IN, 0, sizeof IN);
    T = 1000;
}

static void step(uint32_t buttons, uint32_t ms)    /* run ms in 10 ms ticks */
{
    IN.buttons = buttons;
    uint32_t end = T + ms;
    do {
        g7_remap_tick(&R, T, &IN, &OUT);
        T += 10;
    } while (T < end);
}

static int has_key(uint8_t usage)
{
    for (unsigned j = 0; j < OUT.kbd_key_count; j++) if (OUT.kbd_keys[j] == usage) return 1;
    return 0;
}

#define BTN(b) G7_BIT(G7_BTN_##b)

static void test_eemap(void)
{
    CHECK(g7_ee_write_allowed(0x0C00, 32));
    CHECK(g7_ee_write_allowed(0x15E0, 32));
    CHECK(!g7_ee_write_allowed(0x0BE0, 32));        /* stock profiles */
    CHECK(!g7_ee_write_allowed(0x1600, 1));         /* stock factory cal */
    CHECK(!g7_ee_write_allowed(0x1840, 3));         /* sensor record */
    CHECK(!g7_ee_write_allowed(0x1A00, 1));         /* BT data */
    CHECK(!g7_ee_write_allowed(0x1BE0, 32));
    CHECK(g7_ee_write_allowed(0x1C00, 32));
    CHECK(g7_ee_write_allowed(0x1EF0, 16));
    CHECK(g7_ee_write_allowed(0x1F80, 32));
    CHECK(g7_ee_write_allowed(0x1FE0, 32));
    CHECK(!g7_ee_write_allowed(0x1FF0, 32));        /* straddles a page / end */
    CHECK(!g7_ee_write_allowed(0x0C10, 32));        /* straddles a page */
    CHECK(!g7_ee_write_allowed(0x0C00, 0));
    CHECK(!g7_ee_write_allowed(0x0C00, 33));
    CHECK(g7_ee_cfg_addr(0) == 0x0C00);
    CHECK(g7_ee_cfg_addr(2559) == 0x15FF);
    CHECK(g7_ee_cfg_addr(2560) == 0x1C00);
    CHECK(g7_ee_cfg_addr(G7_EE_CFG_SIZE - 1) == 0x1EFF);
    CHECK(g7_ee_cfg_addr(G7_EE_CFG_SIZE) == 0xFFFF);
    CHECK(G7_EE_CFG_SIZE == 3328);
    /* every cfg page maps to an allowed page */
    for (unsigned off = 0; off < G7_EE_CFG_SIZE; off += 32)
        CHECK(g7_ee_write_allowed(g7_ee_cfg_addr((uint16_t)off), 32));
}

static void test_validate(void)
{
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1); b_end();
    CHECK(g7_cfg_validate(blob, blen) == 1);
    blob[20] ^= 1;  CHECK(g7_cfg_validate(blob, blen) == -3); blob[20] ^= 1;
    CHECK(g7_cfg_validate(blob, blen - 1) == -2);
    blob[2] = 4;    CHECK(g7_cfg_validate(blob, blen) == -1); blob[2] = 1;
    blob[0] = 'X';  CHECK(g7_cfg_validate(blob, blen) == -1); blob[0] = 'G';
    CHECK(g7_cfg_validate(blob, 5) == -1);
    /* bad entry: input out of range */
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 0); b_entry(0, G7_BTN_COUNT, 0, G7_RK_PAD, 0); b_end();
    CHECK(g7_cfg_validate(blob, blen) == -5);
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 0); b_entry(5, 0, 0, G7_RK_PAD, 0); b_end();
    CHECK(g7_cfg_validate(blob, blen) == -5);
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 0); b_entry(0, 0, 0x40, G7_RK_PAD, 0); b_end();
    CHECK(g7_cfg_validate(blob, blen) == -5);
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 0); b_entry(0, 0, 0, 99, 0); b_end();
    CHECK(g7_cfg_validate(blob, blen) == -5);
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 0); b_entry(0, 0, 0, G7_RK_SHIFT, 5); b_end();
    CHECK(g7_cfg_validate(blob, blen) == -5);
    /* bad shift trigger */
    { uint8_t t[4] = {G7_BTN_COUNT, 0xFF, 0xFF, 0xFF};
      b_begin(1, 0); b_profile(t, HOLD4, 1); b_end(); CHECK(g7_cfg_validate(blob, blen) == -4); }
    /* default profile out of range */
    b_begin(1, 1); b_profile(NOTRIG, HOLD4, 1); b_end();
    CHECK(g7_cfg_validate(blob, blen) == -4);
    /* 4 profiles, compile the 3rd */
    b_begin(4, 2);
    for (int p = 0; p < 4; p++) { b_profile(NOTRIG, HOLD4, 1); b_entry(0, G7_BTN_A, 0, G7_RK_KBD, (uint16_t)(0x04 + p)); }
    b_end();
    CHECK(g7_cfg_validate(blob, blen) == 4);
    g7_rprofile_t pr;
    CHECK(g7_cfg_compile(blob, blen, 2, &pr) == 0);
    CHECK(pr.cell[0][G7_BTN_A].b[0].kind == G7_RK_KBD && pr.cell[0][G7_BTN_A].b[0].code == 0x06);
    CHECK(g7_cfg_compile(blob, blen, 4, &pr) == -6);
    /* a full-size 4-profile config fits the EEPROM area */
    CHECK(G7_CFG_HDR + 4 * (G7_CFG_PROF_HDR + 23 * G7_CFG_ENTRY) < G7_EE_CFG_SIZE);
}

static void test_identity_and_analog(void)
{
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1); b_end();
    load(0);
    IN.lx = 100; IN.ly = -200; IN.rx = 300; IN.ry = -400; IN.lt = 77; IN.rt = 0;
    step(BTN(A) | BTN(LT), 10);
    CHECK(OUT.gamepad_buttons == (BTN(A) | BTN(LT)));
    CHECK(OUT.lt == 77 && OUT.rt == 0);              /* analog kept */
    CHECK(OUT.lx == 100 && OUT.ly == -200 && OUT.rx == 300 && OUT.ry == -400);
    step(0, 10);
    CHECK(OUT.gamepad_buttons == 0);
    /* L0 input without entry: disabled */
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 0); b_entry(0, G7_BTN_B, 0, G7_RK_PAD, G7_BTN_B); b_end();
    load(0);
    step(BTN(A) | BTN(B), 10);
    CHECK(OUT.gamepad_buttons == BTN(B));
}

static void test_retarget(void)
{
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_A, 0, G7_RK_KBD, 0x2C);                 /* A -> SPACE */
    b_entry(0, G7_BTN_B, 0, G7_RK_KBD, 0xE1);                 /* B -> L-SHIFT */
    b_entry(0, G7_BTN_RT, 0, G7_RK_MSE, G7_MSE_LEFT);         /* RT -> left click */
    b_entry(0, G7_BTN_X, 0, G7_RK_PAD, G7_BTN_LT);            /* X -> LT full */
    b_entry(0, G7_BTN_Y, 0, G7_RK_MEDIA, 0xCD);               /* Y -> play/pause */
    b_entry(0, G7_BTN_DPAD_UP, 0, G7_RK_MSE, G7_MSE_WHEEL_UP);
    b_entry(0, G7_BTN_DPAD_LEFT, 0, G7_RK_PAD, G7_PAD_LS_UP);
    b_entry(0, G7_BTN_DPAD_RIGHT, 0, G7_RK_MSE, G7_MSE_CUR_RIGHT);
    b_entry(0, G7_BTN_LB, 0, G7_RK_NONE, 0);
    b_end();
    load(0);
    IN.rt = 200;
    step(BTN(A) | BTN(B) | BTN(RT) | BTN(X) | BTN(Y) | BTN(LB), 10);
    CHECK(has_key(0x2C) && OUT.kbd_key_count == 1);
    CHECK(OUT.kbd_modifiers == 0x02);
    CHECK(OUT.mouse_buttons == 0x01);
    CHECK(OUT.rt == 0);                               /* remapped trigger: no analog */
    CHECK(OUT.lt == 255 && (OUT.gamepad_buttons & BTN(LT)));
    CHECK(OUT.consumer_count == 1 && OUT.consumer[0] == 0xCD);
    CHECK((OUT.gamepad_buttons & (BTN(A) | BTN(LB))) == 0);
    step(BTN(DPAD_UP) | BTN(DPAD_LEFT) | BTN(DPAD_RIGHT), 10);
    CHECK(OUT.wheel == 1 && OUT.ly == 2047 && OUT.mouse_dx == G7_REMAP_CURSOR);
    step(BTN(DPAD_UP), 10);
    CHECK(OUT.wheel == 0);                            /* one notch per press */
    /* cursor speed is per time: 4 ms ticks move 8 counts per 10 ms on average */
    long sum = 0;
    IN.buttons = BTN(DPAD_RIGHT);
    g7_remap_tick(&R, T, &IN, &OUT);            /* step() ticked every 10 ms up to T - 10 */
    for (int i = 0; i < 25; i++) {              /* then 100 ms of 4 ms ticks */
        T += 4;
        g7_remap_tick(&R, T, &IN, &OUT);
        sum += OUT.mouse_dx;
    }
    CHECK(sum == 80);
}

/* KBD code high byte = HID modifier mask held with the key (workbench
 * 123/symbols tab and Ctrl/Shift/Alt/GUI combos). */
static void test_kbd_modifier_combo(void)
{
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_A, 0, G7_RK_KBD, 0x021E);               /* A -> '!' (L-Shift + 1) */
    b_entry(0, G7_BTN_B, 0, G7_RK_KBD, 0x0906);               /* B -> L-Ctrl + L-GUI + c */
    b_entry(0, G7_BTN_X, 0, G7_RK_KBD, 0x01E1);               /* X -> L-Ctrl + L-Shift (mods only) */
    b_end();
    load(0);
    step(BTN(A), 10);
    CHECK(has_key(0x1E) && OUT.kbd_key_count == 1 && OUT.kbd_modifiers == 0x02);
    step(0, 10);
    CHECK(OUT.kbd_key_count == 0 && OUT.kbd_modifiers == 0);
    step(BTN(B), 10);
    CHECK(has_key(0x06) && OUT.kbd_key_count == 1 && OUT.kbd_modifiers == 0x09);
    step(BTN(A) | BTN(B), 10);
    CHECK(OUT.kbd_key_count == 2 && OUT.kbd_modifiers == 0x0B);
    step(BTN(X), 10);
    CHECK(OUT.kbd_key_count == 0 && OUT.kbd_modifiers == 0x03);
    /* low byte past the keyboard page is still rejected */
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1); b_entry(0, G7_BTN_A, 0, G7_RK_KBD, 0x02E8); b_end();
    CHECK(g7_cfg_validate(blob, blen) < 0);
}

static void test_tap_hold_dbl(void)
{
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_A, G7_ACT_HOLD, G7_RK_KBD, 0x05);      /* A: tap = PAD A, hold = KBD b */
    b_entry(0, G7_BTN_B, G7_ACT_DBL, G7_RK_KBD, 0x06);       /* B: tap = PAD B, dbl = KBD c */
    b_end();
    load(0);
    /* short tap: nothing while down, pulse after release */
    step(BTN(A), 100);
    CHECK(OUT.gamepad_buttons == 0 && OUT.kbd_key_count == 0);
    step(0, 10);
    CHECK(OUT.gamepad_buttons == BTN(A));
    step(0, 50);
    CHECK(OUT.gamepad_buttons == 0);
    /* long hold: hold binding from 180 ms until release, no tap */
    step(BTN(A), 200);
    CHECK(has_key(0x05) && OUT.gamepad_buttons == 0);
    step(BTN(A), 500);
    CHECK(has_key(0x05));
    step(0, 10);
    CHECK(!has_key(0x05) && OUT.gamepad_buttons == 0);
    step(0, 100);
    CHECK(OUT.gamepad_buttons == 0);
    /* double tap */
    step(BTN(B), 50); step(0, 60); step(BTN(B), 10);
    CHECK(has_key(0x06) && OUT.gamepad_buttons == 0);
    step(BTN(B), 300);
    CHECK(has_key(0x06));
    step(0, 10);
    CHECK(!has_key(0x06));
    step(0, 300);
    CHECK(OUT.gamepad_buttons == 0);                  /* no stray tap after a dbl */
    /* single tap on a dbl key: nothing inside the window, tap pulse after it */
    load(0);
    step(BTN(B), 50); step(0, 60);
    CHECK(OUT.gamepad_buttons == 0);
    step(0, 80);
    step(0, 10);
    CHECK(OUT.gamepad_buttons == BTN(B));
    /* long press on a dbl-only key: tap binding held from 180 ms */
    load(0);
    step(BTN(B), 200);
    CHECK(OUT.gamepad_buttons == BTN(B));
    step(0, 10);
    CHECK(OUT.gamepad_buttons == 0);
}

static void test_toggle_latch_turbo(void)
{
    b_begin(1, 0); b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_X, G7_ACT_TOGGLE, G7_RK_KBD, 0x07);    /* X: tap PAD X + toggle KBD d */
    b_entry(0, G7_BTN_Y, G7_ACT_TAP | 0x20, G7_RK_PAD, G7_BTN_Y);   /* Y latched */
    b_entry(0, G7_BTN_RB, G7_ACT_TAP | 0x10, G7_RK_PAD, G7_BTN_RB); /* RB turbo */
    b_end();
    load(0);
    step(BTN(X), 10);
    CHECK(has_key(0x07) && (OUT.gamepad_buttons & BTN(X)));
    step(0, 50);
    CHECK(has_key(0x07) && !(OUT.gamepad_buttons & BTN(X)));
    step(BTN(X), 10); step(0, 10);
    CHECK(!has_key(0x07));
    /* latch: on after first press+release, off after the second */
    step(BTN(Y), 20); step(0, 50);
    CHECK(OUT.gamepad_buttons & BTN(Y));
    step(BTN(Y), 20);
    CHECK(OUT.gamepad_buttons & BTN(Y));
    step(0, 20);
    CHECK(!(OUT.gamepad_buttons & BTN(Y)));
    /* turbo: alternates while held */
    int on = 0, off = 0;
    IN.buttons = BTN(RB);
    for (int t = 0; t < 20; t++) {
        g7_remap_tick(&R, T, &IN, &OUT); T += 5;
        if (OUT.gamepad_buttons & BTN(RB)) on++; else off++;
    }
    CHECK(on >= 8 && off >= 8);
    step(0, 20);
    CHECK(!(OUT.gamepad_buttons & BTN(RB)));
}

/* A shift button bound in another layer acts as that binding when pressed while that layer
 * is on (hold R4 = SHIFT1, then L4 = SHIFT2 button bound to left click in SHIFT1). */
static void test_shift_dual_role(void)
{
    uint8_t trig[4] = {G7_BTN_R4, G7_BTN_L4, 0xFF, 0xFF};
    uint8_t mode[4] = {0, 0, 0, 0};
    b_begin(1, 0); b_profile(trig, mode, 1);
    b_entry(1, G7_BTN_L4, 0, G7_RK_MSE, G7_MSE_LEFT);        /* SHIFT1: L4 -> left click */
    b_entry(2, G7_BTN_A, 0, G7_RK_KBD, 0x68);                 /* SHIFT2: A -> F13 */
    b_end();
    load(0);
    /* L4 alone: still the SHIFT2 button */
    step(BTN(L4), 10);
    CHECK(R.layer == 2 && OUT.mouse_buttons == 0);
    step(BTN(L4) | BTN(A), 10);
    CHECK(has_key(0x68));
    step(0, 10); step(0, 10);
    CHECK(R.layer == 0 && OUT.kbd_key_count == 0);
    /* R4 held, then L4: left click for as long as L4 is held, layer stays 1 */
    step(BTN(R4), 10);
    CHECK(R.layer == 1);
    step(BTN(R4) | BTN(L4), 10);
    CHECK(R.layer == 1 && OUT.mouse_buttons == 0x01);
    step(BTN(R4) | BTN(L4), 50);
    CHECK(R.layer == 1 && OUT.mouse_buttons == 0x01);
    step(BTN(L4), 10);                                /* R4 let go first: L4 stays a click */
    CHECK(R.layer == 0 && OUT.mouse_buttons == 0x01);
    step(0, 10);
    CHECK(OUT.mouse_buttons == 0 && R.as_key == 0);
    /* and next time alone it is the SHIFT2 button again */
    step(BTN(L4), 10);
    CHECK(R.layer == 2 && OUT.mouse_buttons == 0);
    step(0, 10);
    /* L4 first, then R4: L4 is the SHIFT2 button (highest wins), R4 is not bound in SHIFT2 */
    step(BTN(L4), 10); step(BTN(L4) | BTN(R4), 10);
    CHECK(R.layer == 2 && OUT.mouse_buttons == 0);
    step(0, 10);

    /* bound in its own layer: L4 holds Ctrl+Alt while it holds SHIFT2; A adds F1 */
    b_begin(1, 0); b_profile(trig, mode, 1);
    b_entry(1, G7_BTN_L4, 0, G7_RK_MSE, G7_MSE_LEFT);
    b_entry(2, G7_BTN_L4, 0, G7_RK_KBD, 0x01E2);             /* SHIFT2: L4 -> L-CTRL + L-ALT */
    b_entry(2, G7_BTN_A, 0, G7_RK_KBD, 0x053A);               /* SHIFT2: A -> CTRL+ALT+F1 */
    b_end();
    load(0);
    step(BTN(L4), 10);
    CHECK(R.layer == 2 && OUT.kbd_modifiers == 0x05 && OUT.kbd_key_count == 0);
    step(BTN(L4), 300);
    CHECK(R.layer == 2 && OUT.kbd_modifiers == 0x05);
    step(BTN(L4) | BTN(A), 10);
    CHECK(OUT.kbd_modifiers == 0x05 && has_key(0x3A) && OUT.gamepad_buttons == 0);
    step(BTN(L4), 10);
    CHECK(OUT.kbd_modifiers == 0x05 && OUT.kbd_key_count == 0);
    step(0, 10);
    CHECK(R.layer == 0 && OUT.kbd_modifiers == 0);
    /* R4 held, then L4: still left click, no Ctrl+Alt */
    step(BTN(R4), 10); step(BTN(R4) | BTN(L4), 10);
    CHECK(R.layer == 1 && OUT.mouse_buttons == 0x01 && OUT.kbd_modifiers == 0);
    step(0, 10); step(0, 10);
    CHECK(OUT.mouse_buttons == 0 && R.as_key == 0);
}

static void test_shift_layers(void)
{
    uint8_t trig[4] = {G7_BTN_L4, G7_BTN_R4, G7_BTN_M, G7_BTN_L5};
    uint8_t mode[4] = {0, 0, 0, 1};
    b_begin(1, 0); b_profile(trig, mode, 1);
    b_entry(1, G7_BTN_A, 0, G7_RK_KBD, 0x2C);                 /* SHIFT1: A -> SPACE */
    b_entry(2, G7_BTN_A, 0, G7_RK_KBD, 0x15);                 /* SHIFT2: A -> r */
    b_entry(4, G7_BTN_B, 0, G7_RK_MSE, G7_MSE_RIGHT);         /* SHIFT4: B -> right click */
    b_entry(0, G7_BTN_R5, 0, G7_RK_SHIFT, 3);                 /* R5 binding = SET 3 HOLD */
    b_entry(3, G7_BTN_X, 0, G7_RK_SYS, G7_SYS_PROFILE_CYCLE);
    b_end();
    load(0);
    step(BTN(L4), 10);
    CHECK(OUT.gamepad_buttons == 0);                  /* shift key itself outputs nothing */
    step(BTN(L4) | BTN(A), 10);
    CHECK(R.layer == 1 && has_key(0x2C) && OUT.gamepad_buttons == 0);
    step(BTN(L4) | BTN(A) | BTN(B), 10);
    CHECK(OUT.gamepad_buttons == BTN(B));             /* inherited from L0 */
    step(BTN(A), 10);                                 /* shift released, A still held: keeps layer 1 */
    CHECK(R.layer == 0 && has_key(0x2C));
    step(0, 10);
    CHECK(OUT.kbd_key_count == 0);
    step(BTN(A), 10);
    CHECK(OUT.gamepad_buttons == BTN(A));
    step(0, 10);
    /* higher set wins */
    step(BTN(L4) | BTN(R4) | BTN(A), 10);
    CHECK(R.layer == 2 && has_key(0x15));
    step(0, 10);
    /* toggle set 4 */
    step(BTN(L5), 10); step(0, 10);
    CHECK(R.layer == 4);
    step(BTN(B), 10);
    CHECK(OUT.mouse_buttons == 0x02 && OUT.gamepad_buttons == 0);
    step(0, 10);
    step(BTN(L5), 10); step(0, 10);
    CHECK(R.layer == 0);
    /* SHIFT binding on a normal key (1 tick latency) + sys event */
    step(BTN(R5), 20);
    CHECK(R.layer == 3);
    IN.buttons = BTN(R5) | BTN(X);
    g7_remap_tick(&R, T, &IN, &OUT); T += 10;
    CHECK(R.events & G7_REMAP_EV_PROFILE_CYCLE);
    g7_remap_tick(&R, T, &IN, &OUT); T += 10;
    CHECK(R.events == 0);                             /* edge only */
    step(0, 20);
    CHECK(R.layer == 0);
}

static void test_v2_gyro(void)
{
    /* two v2 profiles: P0 mouse gyro + L4 sniper binding, P1 gyro block bad later */
    b_begin(2, 0);
    blob[2] = 2;
    b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_L4, G7_ACT_TAP, G7_RK_MSE, G7_MSE_SNIPER);
    b_entry(0, G7_BTN_R4, G7_ACT_TAP, G7_RK_MSE, G7_MSE_GYRO_CLUTCH);
    b_entry(0, G7_BTN_L5, G7_ACT_TAP, G7_RK_MSE, G7_MSE_GYRO_ENABLE);
    b_entry(0, G7_BTN_R5, G7_ACT_TAP, G7_RK_MSE, G7_MSE_GYRO_RECENTER);
    static const uint8_t gy0[12] = { G7_GYRO_MOUSE, G7_GACT_HOLD, G7_BTN_LT, G7_GSPACE_LOCAL_YAW,
                                     30, 45, 12, 75, G7_GYRO_INV_Y, 0, 0, 0 };
    memcpy(blob + blen, gy0, 12); blen += 12;
    unsigned p1 = blen;
    b_profile(NOTRIG, HOLD4, 1);
    static const uint8_t gy1[12] = { G7_GYRO_DPAD, 0, 0xFF, 0, 25, 45, 12, 75, 0, 0, 0, 0 };
    memcpy(blob + blen, gy1, 12); blen += 12;
    b_end();
    CHECK(g7_cfg_validate(blob, blen) == 2);
    g7_rprofile_t pr;
    CHECK(g7_cfg_compile(blob, blen, 0, &pr) == 0);
    CHECK(pr.gyro.mode == G7_GYRO_MOUSE && pr.gyro.act == G7_GACT_HOLD && pr.gyro.btn == G7_BTN_LT);
    CHECK(pr.gyro.p1 == 30 && pr.gyro.p2 == 45 && pr.gyro.p3 == 12 && pr.gyro.p4 == 75);
    CHECK(pr.gyro.flags == G7_GYRO_INV_Y && pr.gyro.space == G7_GSPACE_LOCAL_YAW);
    CHECK(g7_cfg_compile(blob, blen, 1, &pr) == 0);
    CHECK(pr.gyro.mode == G7_GYRO_DPAD && pr.gyro.btn == 0xFF);
    /* bad gyro blocks */
    uint8_t *g1 = blob + blen - 12;
    g1[0] = G7_GYRO_MODES; b_end(); CHECK(g7_cfg_validate(blob, blen) == -5); g1[0] = G7_GYRO_DPAD;
    g1[1] = G7_GACT_COUNT; b_end(); CHECK(g7_cfg_validate(blob, blen) == -5); g1[1] = 0;
    g1[2] = G7_BTN_COUNT;  b_end(); CHECK(g7_cfg_validate(blob, blen) == -5); g1[2] = 0xFF;
    g1[3] = G7_GSPACE_COUNT; b_end(); CHECK(g7_cfg_validate(blob, blen) == -5); g1[3] = 0;
    g1[8] = 4;             b_end(); CHECK(g7_cfg_validate(blob, blen) == -5); g1[8] = 0;
    b_end(); CHECK(g7_cfg_validate(blob, blen) == 2);
    /* truncated gyro block */
    blen -= 1; b_end(); CHECK(g7_cfg_validate(blob, blen) < 0); blen += 1; b_end();
    (void)p1;
    /* identity profile: gyro off */
    g7_rprofile_identity(&pr);
    CHECK(pr.gyro.mode == G7_GYRO_OFF);
    /* runtime: requests from MSE gyro codes */
    load(0);
    step(BTN(L4), 20);  CHECK(R.greq == G7_GREQ_SNIPER);
    step(BTN(L4) | BTN(R4), 20); CHECK(R.greq == (G7_GREQ_SNIPER | G7_GREQ_CLUTCH));
    step(BTN(L5), 20);  CHECK(R.greq == G7_GREQ_ENABLE);
    step(0, 20);        CHECK(R.greq == 0);
    IN.buttons = BTN(R5);
    g7_remap_tick(&R, T, &IN, &OUT); T += 10;
    CHECK(R.greq == G7_GREQ_RECENTER);
    g7_remap_tick(&R, T, &IN, &OUT); T += 10;
    CHECK(R.greq == 0);                               /* edge only */
    CHECK(R.unsupported == 0);
    /* v1 blob still loads (gyro off) */
    b_begin(1, 0);
    b_profile(NOTRIG, HOLD4, 1);
    b_end();
    CHECK(g7_cfg_validate(blob, blen) == 1);
    CHECK(g7_cfg_compile(blob, blen, 0, &pr) == 0 && pr.gyro.mode == G7_GYRO_OFF);
}

/* ---- v3 macros ---- */
typedef struct { uint8_t kind; uint16_t code; uint16_t start, dur; } mstep_t;
static unsigned mac_cnt_off;

static void b_macros_begin(void)
{
    blob[2] = 3;
    mac_cnt_off = blen;
    blob[blen++] = 0;
}

static void b_macro(uint8_t mode, uint16_t length, const char *name, const mstep_t *st, unsigned n)
{
    unsigned nl = (unsigned)strlen(name);
    blob[blen++] = mode;
    blob[blen++] = (uint8_t)n;
    blob[blen++] = (uint8_t)nl;
    blob[blen++] = (uint8_t)length;
    blob[blen++] = (uint8_t)(length >> 8);
    memcpy(blob + blen, name, nl);
    blen += nl;
    for (unsigned k = 0; k < n; k++) {
        uint8_t *q = blob + blen;
        q[0] = st[k].kind; q[1] = 0;
        q[2] = (uint8_t)st[k].code; q[3] = (uint8_t)(st[k].code >> 8);
        q[4] = (uint8_t)st[k].start; q[5] = (uint8_t)(st[k].start >> 8);
        q[6] = (uint8_t)st[k].dur; q[7] = (uint8_t)(st[k].dur >> 8);
        blen += G7_MACRO_STEP;
    }
    blob[mac_cnt_off]++;
}

static void load_macros(unsigned idx)
{
    CHECK(g7_cfg_macros(blob, blen, R.mac) >= 0);
    load(idx);
}

static void tick1(uint32_t buttons)
{
    IN.buttons = buttons;
    g7_remap_tick(&R, T, &IN, &OUT);
    T += 10;
}

static const uint8_t GY_OFF[12] = {0, 0, 0xFF, 0, 25, 20, 6, 75, 0, 80, 15, 0};

/* One profile: A tap = M1, B tap = M2, X tap = M3, Y tap = M4, LB tap = M5 (empty),
 * RB hold = M6 (with a tap too), plus the macros given. */
static void build_macro_cfg(const uint8_t modes[4])
{
    static const mstep_t m1[] = {{G7_RK_KBD, 0x04, 0, 30}, {G7_RK_KBD, 0x05, 40, 20}};      /* a 0-30, b 40-60 */
    static const mstep_t m2[] = {{G7_RK_KBD, 0x06, 0, 20}};                                 /* c 0-20, cycle 20 */
    static const mstep_t m3[] = {{G7_MK_MOVE_Y, 18, 0, 56}, {G7_MK_MOVE_X, (uint16_t)-7, 10, 5},
                                 {G7_RK_KBD, 0x07, 44, 4}, {G7_RK_MSE, G7_MSE_WHEEL_UP, 0, 30}};
    static const mstep_t m4[] = {{G7_RK_PAD, G7_BTN_X, 0, 20}, {G7_RK_KBD, 0x02E0, 10, 10}};  /* pad X, ctrl+shift; 40 ms cycle */
    static const mstep_t m6[] = {{G7_RK_MEDIA, 0xE9, 0, 20}};
    b_begin(2, 0);
    blob[2] = 3;
    b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_A, G7_ACT_TAP, G7_RK_MACRO, 0);
    b_entry(0, G7_BTN_B, G7_ACT_TAP, G7_RK_MACRO, 1);
    b_entry(0, G7_BTN_X, G7_ACT_TAP, G7_RK_MACRO, 2);
    b_entry(0, G7_BTN_Y, G7_ACT_TAP, G7_RK_MACRO, 3);
    b_entry(0, G7_BTN_LB, G7_ACT_TAP, G7_RK_MACRO, 4);
    b_entry(0, G7_BTN_RB, G7_ACT_HOLD, G7_RK_MACRO, 5);
    memcpy(blob + blen, GY_OFF, 12); blen += 12;
    b_profile(NOTRIG, HOLD4, 1);                      /* profile 2: no macro bindings */
    memcpy(blob + blen, GY_OFF, 12); blen += 12;
    b_macros_begin();
    b_macro(modes[0], 0, "M1 TWO KEYS", m1, 2);
    b_macro(modes[1], 0, "M2 LOOP", m2, 1);
    b_macro(modes[2], 0, "M3 MOVE", m3, 4);
    b_macro(modes[3], 40, "M4", m4, 2);
    b_macro(G7_MMODE_ONCE, 0, "", 0, 0);              /* M5: empty */
    b_macro(G7_MMODE_COMPLETE, 0, "M6 VOL", m6, 1);
    b_end();
}

static void test_v3_macros(void)
{
    static const uint8_t ONCE4[4] = {G7_MMODE_ONCE, G7_MMODE_HOLD_LOOP, G7_MMODE_COMPLETE, G7_MMODE_TOGGLE_LOOP};
    build_macro_cfg(ONCE4);
    CHECK(g7_cfg_validate(blob, blen) == 2);
    g7_rmacro_t mt[G7_MACROS];
    CHECK(g7_cfg_macros(blob, blen, mt) == 6);
    CHECK(mt[0].n == 2 && mt[0].total == 60 && mt[0].mode == G7_MMODE_ONCE);
    CHECK(mt[2].n == 4 && mt[2].total == 56);
    CHECK(mt[4].n == 0 && mt[6].n == 0 && mt[7].n == 0);
    CHECK(mt[0].step[0] == G7_RK_KBD && mt[0].step[2] == 0x04);

    /* ONCE, held past its end: a (0-30), b (40-60), then nothing although still held */
    load_macros(0);
    tick1(BTN(A)); CHECK(has_key(0x04) && !has_key(0x05));      /*  0 */
    tick1(BTN(A)); CHECK(has_key(0x04));                        /* 10 */
    tick1(BTN(A)); CHECK(has_key(0x04));                        /* 20 */
    tick1(BTN(A)); CHECK(!has_key(0x04) && !has_key(0x05));     /* 30 */
    tick1(BTN(A)); CHECK(has_key(0x05));                        /* 40 */
    tick1(BTN(A)); CHECK(has_key(0x05));                        /* 50 */
    tick1(BTN(A)); CHECK(OUT.kbd_key_count == 0);               /* 60: done */
    step(BTN(A), 100); CHECK(OUT.kbd_key_count == 0);          /* no restart while held */
    tick1(0); tick1(BTN(A)); CHECK(has_key(0x04));              /* new press: plays again */
    /* ONCE stops on release */
    tick1(0); CHECK(OUT.kbd_key_count == 0);
    tick1(BTN(A)); tick1(BTN(A)); tick1(BTN(A)); tick1(BTN(A)); /* 0..30 */
    tick1(0); CHECK(OUT.kbd_key_count == 0);                    /* released at 40: b not sent */

    /* HOLD_LOOP (M2, cycle 20 ms: c on 0-20): repeats while held, stops on release */
    load_macros(0);
    int on = 0;
    for (int t = 0; t < 10; t++) { tick1(BTN(B)); on += has_key(0x06); }
    CHECK(on == 10);                                            /* c continuous across cycles */
    tick1(0); CHECK(OUT.kbd_key_count == 0);

    /* COMPLETE (M3): a 10 ms tap plays all 56 ms; MOVE totals exact; 4 ms step seen once;
       one wheel click */
    load_macros(0);
    int dy = 0, dx = 0, seen7 = 0, wheel = 0, ticks = 0;
    for (int t = 0; t < 12; t++) {
        tick1(t == 0 ? BTN(X) : 0);
        dy += OUT.mouse_dy; dx += OUT.mouse_dx; seen7 += has_key(0x07); wheel += OUT.wheel;
        if (OUT.mouse_dy) ticks++;
    }
    CHECK(dy == 18 && dx == -7);
    CHECK(seen7 == 1);
    CHECK(wheel == 1);
    CHECK(ticks == 6);                                          /* 0..50: spread over the step */
    /* COMPLETE ignores a new press while playing */
    load_macros(0);
    tick1(BTN(X)); tick1(0); tick1(0); tick1(BTN(X));           /* re-press at 30 */
    dy = OUT.mouse_dy;
    for (int t = 0; t < 10; t++) { tick1(BTN(X)); dy += OUT.mouse_dy; }
    CHECK(dy < 18);                                             /* not restarted: rest of one run only */

    /* TOGGLE_LOOP (M4, 40 ms cycle): press starts, press again stops */
    load_macros(0);
    CHECK(R.mac[3].total == 40);
    tick1(BTN(Y)); CHECK(OUT.gamepad_buttons == BTN(X) && OUT.kbd_modifiers == 0);  /*  0 */
    tick1(0); CHECK(OUT.gamepad_buttons == BTN(X) && OUT.kbd_modifiers == 0x03);    /* 10 */
    tick1(0); CHECK(OUT.gamepad_buttons == 0 && OUT.kbd_modifiers == 0);            /* 20 */
    tick1(0); CHECK(OUT.gamepad_buttons == 0);                                     /* 30 */
    tick1(0); CHECK(OUT.gamepad_buttons == BTN(X));                                /* 40: again */
    step(0, 100);
    tick1(BTN(Y)); tick1(0);
    CHECK(OUT.gamepad_buttons == 0 && OUT.kbd_modifiers == 0);  /* stopped */
    step(0, 100); CHECK(OUT.gamepad_buttons == 0);
    int xs = 0;                                                 /* and starts again */
    tick1(BTN(Y)); xs += !!(OUT.gamepad_buttons & BTN(X));
    for (int t = 0; t < 7; t++) { tick1(0); xs += !!(OUT.gamepad_buttons & BTN(X)); }
    CHECK(xs == 4);                                             /* 0,10 and 40,50 */

    /* empty macro: counted as unsupported, outputs nothing */
    load_macros(0);
    tick1(BTN(LB)); CHECK(R.unsupported == 1 && OUT.kbd_key_count == 0 && OUT.gamepad_buttons == 0);
    tick1(BTN(LB)); CHECK(R.unsupported == 1);                  /* edge only */

    /* hold slot -> M6 (COMPLETE): starts once the hold is decided */
    load_macros(0);
    step(BTN(RB), 170); CHECK(OUT.consumer_count == 0);
    step(BTN(RB), 30);  CHECK(OUT.consumer_count == 1 && OUT.consumer[0] == 0xE9);

    /* a profile reload stops a playing macro */
    load_macros(0);
    tick1(BTN(B)); CHECK(has_key(0x06));
    load_macros(1);
    tick1(BTN(B)); CHECK(OUT.kbd_key_count == 0 && (OUT.gamepad_buttons & BTN(B)));

    /* validation of the macro section */
    build_macro_cfg(ONCE4);
    CHECK(g7_cfg_validate(blob, blen) == 2);
    unsigned m1 = mac_cnt_off + 1;                              /* M1: mode, n, nl, len */
    blob[m1] = G7_MMODE_COUNT; b_end(); CHECK(g7_cfg_validate(blob, blen) == -7); blob[m1] = 0;
    blob[m1 + 1] = G7_MACRO_STEPS + 1; b_end(); CHECK(g7_cfg_validate(blob, blen) == -7); blob[m1 + 1] = 2;
    unsigned st0 = m1 + G7_MACRO_HDR + 11;                      /* M1 step 0 */
    blob[st0] = G7_RK_SHIFT; b_end(); CHECK(g7_cfg_validate(blob, blen) == -7); blob[st0] = G7_RK_KBD;
    blob[st0 + 1] = 1; b_end(); CHECK(g7_cfg_validate(blob, blen) == -7); blob[st0 + 1] = 0;
    blob[mac_cnt_off] = G7_MACROS + 1; b_end(); CHECK(g7_cfg_validate(blob, blen) == -7); blob[mac_cnt_off] = 6;
    b_end(); CHECK(g7_cfg_validate(blob, blen) == 2);
    blen -= 1; b_end(); CHECK(g7_cfg_validate(blob, blen) < 0);
    CHECK(g7_cfg_macros(blob, blen, mt) < 0 && mt[0].n == 0);    /* invalid: all empty */
    blen += 1; b_end();
    /* v2 blob: no macros, macro bindings count as unsupported */
    b_begin(1, 0); blob[2] = 2;
    b_profile(NOTRIG, HOLD4, 1);
    b_entry(0, G7_BTN_A, G7_ACT_TAP, G7_RK_MACRO, 0);
    memcpy(blob + blen, GY_OFF, 12); blen += 12;
    b_end();
    CHECK(g7_cfg_validate(blob, blen) == 1 && g7_cfg_macros(blob, blen, mt) == 0);
    load_macros(0);
    tick1(BTN(A)); CHECK(R.unsupported == 1 && OUT.kbd_key_count == 0);
    /* a v3 blob with all 8 macros at 64 steps each still fits the EEPROM area? (no: the
       encoder must refuse; the format allows more than the area holds) */
    CHECK(G7_MACROS * (G7_MACRO_HDR + G7_MACRO_NAME + G7_MACRO_STEPS * G7_MACRO_STEP) > G7_EE_CFG_SIZE);
}

int main(void)
{
    test_eemap();
    test_validate();
    test_identity_and_analog();
    test_retarget();
    test_kbd_modifier_combo();
    test_tap_hold_dbl();
    test_toggle_latch_turbo();
    test_shift_layers();
    test_shift_dual_role();
    test_v2_gyro();
    test_v3_macros();
    printf("test_remap: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
