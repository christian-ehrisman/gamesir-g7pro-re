#include <stdio.h>
#include "g7_keys.h"

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

int main(void)
{
    /* Raw logical mapping for every ID. */
    CHECK(G7_ID_BIT(G7_ID_DPAD_UP) == 0x00000001u);
    CHECK(G7_ID_BIT(G7_ID_TRIGGER1) == 0x00040000u);
    CHECK(G7_ID_BIT(G7_ID_32) == 0x80000000u);

    uint32_t m = g7_keys_logical_mask(G7_KEY1_L1 | G7_KEY1_CROSS | G7_KEY1_OPTIONS);
    CHECK((m & G7_ID_BIT(G7_ID_L1)) != 0);
    CHECK((m & G7_ID_BIT(G7_ID_CROSS)) != 0);
    CHECK((m & G7_ID_BIT(G7_ID_OPTIONS)) != 0);
    CHECK((m & G7_ID_BIT(G7_ID_L1)) != 0);
    CHECK((m & ~(G7_ID_BIT(G7_ID_L1) | G7_ID_BIT(G7_ID_CROSS) | G7_ID_BIT(G7_ID_OPTIONS))) == 0);

    /* D-pad IDs 1..4 <- key1 bits 0..3. */
    CHECK(g7_keys_logical_mask(G7_KEY1_DPAD_UP) == G7_ID_BIT(G7_ID_DPAD_UP));
    CHECK(g7_keys_logical_mask(G7_KEY1_DPAD_DOWN) == G7_ID_BIT(G7_ID_DPAD_DOWN));
    CHECK(g7_keys_logical_mask(G7_KEY1_DPAD_LEFT) == G7_ID_BIT(G7_ID_DPAD_LEFT));
    CHECK(g7_keys_logical_mask(G7_KEY1_DPAD_RIGHT) == G7_ID_BIT(G7_ID_DPAD_RIGHT));

    /* ID19/20 combine virtual trigger full-press with end-stop bits. */
    CHECK(g7_keys_logical_mask(G7_KEY1_TRIGGER1) == G7_ID_BIT(G7_ID_TRIGGER1));
    CHECK(g7_keys_logical_mask(G7_KEY1_ENDSTOP1) == G7_ID_BIT(G7_ID_TRIGGER1));
    CHECK(g7_keys_logical_mask(G7_KEY1_TRIGGER2) == G7_ID_BIT(G7_ID_TRIGGER2));
    CHECK(g7_keys_logical_mask(G7_KEY1_ENDSTOP2) == G7_ID_BIT(G7_ID_TRIGGER2));

    /* Extra IDs: 17=bit8, 18=bit10, 31=bit9, 32=bit11, 16=bit21. */
    CHECK(g7_keys_logical_mask(G7_KEY1_BIT(8)) == G7_ID_BIT(G7_ID_17));
    CHECK(g7_keys_logical_mask(G7_KEY1_BIT(10)) == G7_ID_BIT(G7_ID_18));
    CHECK(g7_keys_logical_mask(G7_KEY1_BIT(9)) == G7_ID_BIT(G7_ID_31));
    CHECK(g7_keys_logical_mask(G7_KEY1_BIT(11)) == G7_ID_BIT(G7_ID_32));
    CHECK(g7_keys_logical_mask(G7_KEY1_BIT(21)) == G7_ID_BIT(G7_ID_16));
    CHECK(g7_keys_logical_mask(0u) == 0u);

    /* Edge mask tests only changed-and-held bits. */
    uint32_t changed = G7_KEY1_CROSS | G7_KEY1_L1;
    uint32_t em = g7_keys_edge_mask(G7_KEY1_CROSS | G7_KEY1_SQUARE, changed);
    CHECK(em == G7_ID_BIT(G7_ID_CROSS));

    /* Hat table spot checks (stock 0x1e595a0). */
    CHECK(g7_keys_hat(0x0) == 0xF);
    CHECK(g7_keys_hat(0x1) == 0x0);  /* up */
    CHECK(g7_keys_hat(0x2) == 0x4);  /* down */
    CHECK(g7_keys_hat(0x4) == 0x6);  /* left */
    CHECK(g7_keys_hat(0x8) == 0x2);  /* right */

    /* Debounce tracker matches 0x1e16e18 semantics. */
    g7_key_debounce_t db;
    g7_key_debounce_init(&db);
    CHECK(g7_key_debounce_step(&db, G7_KEY1_CROSS) == 0u);
    CHECK(db.accepted == G7_KEY1_CROSS);
    CHECK(db.timer == 10);
    /* Indices held for the settle window, edges fire when the timer expires. */
    for (unsigned i = 0; i < 9; i++) {
        CHECK(g7_key_debounce_step(&db, G7_KEY1_CROSS) == 0u);
    }
    uint32_t edge = g7_key_debounce_step(&db, G7_KEY1_CROSS);
    CHECK(edge == G7_KEY1_CROSS);
    CHECK(db.timer == 10);
    /* Sticky Cross edge: only set when Cross newly pressed while held. */
    CHECK(db.bit14_level == 1);

    /* New press of Cross after release sets sticky on the expiry tick. */
    (void)g7_key_debounce_step(&db, 0u);
    CHECK(db.bit14_level == 0 && db.bit14_sticky == 0);
    for (unsigned i = 0; i < 10; i++) {
        (void)g7_key_debounce_step(&db, 0u); /* settle release + expire */
    }
    /* Re-press lands as new accepted sample; after settle edge fires. */
    (void)g7_key_debounce_step(&db, G7_KEY1_CROSS);
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_key_debounce_step(&db, G7_KEY1_CROSS);
    }
    edge = g7_key_debounce_step(&db, G7_KEY1_CROSS);
    CHECK((edge & G7_KEY1_CROSS) != 0);
    CHECK(db.bit14_level == 1 && db.bit14_sticky == 1);

    /* Combo bits 7+19 pressed together toggle combo_flag (0->1, not sticky 1). */
    g7_key_debounce_init(&db);
    uint32_t combo = G7_KEY1_BIT(7) | G7_KEY1_BIT(19);
    (void)g7_key_debounce_step(&db, combo);
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_key_debounce_step(&db, combo);
    }
    CHECK(g7_key_debounce_step(&db, combo) == combo);
    CHECK(db.combo_flag == 1);
    /* Hold does not retoggle on later expiry windows. */
    for (unsigned i = 0; i < 10; i++) {
        (void)g7_key_debounce_step(&db, combo);
    }
    CHECK(db.combo_flag == 1);
    /* Release, settle, press both again -> toggles back to 0. */
    (void)g7_key_debounce_step(&db, 0u);
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_key_debounce_step(&db, 0u);
    }
    CHECK(g7_key_debounce_step(&db, 0u) == combo);
    (void)g7_key_debounce_step(&db, combo);
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_key_debounce_step(&db, combo);
    }
    CHECK(g7_key_debounce_step(&db, combo) == combo);
    CHECK(db.combo_flag == 0);
    /* Only one of the two bits needs to have changed while both are held. */
    g7_key_debounce_init(&db);
    (void)g7_key_debounce_step(&db, G7_KEY1_BIT(7));
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_key_debounce_step(&db, G7_KEY1_BIT(7));
    }
    (void)g7_key_debounce_step(&db, G7_KEY1_BIT(7)); /* expired, prev=bit7 */
    (void)g7_key_debounce_step(&db, combo);          /* accept combo */
    for (unsigned i = 0; i < 9; i++) {
        (void)g7_key_debounce_step(&db, combo);
    }
    uint32_t edge2 = g7_key_debounce_step(&db, combo);
    CHECK(edge2 == G7_KEY1_BIT(19)); /* only bit19 changed */
    CHECK(db.combo_flag == 1);

    /* Profile hotkey combos: M + face button -> profile 1..4, first match
     * order Triangle(1), Circle(2), Cross(3), Square(4). */
    CHECK(g7_keys_profile_hotkey(G7_KEY1_HOTKEY_PROFILE1) == 1);
    CHECK(g7_keys_profile_hotkey(G7_KEY1_HOTKEY_PROFILE2) == 2);
    CHECK(g7_keys_profile_hotkey(G7_KEY1_HOTKEY_PROFILE3) == 3);
    CHECK(g7_keys_profile_hotkey(G7_KEY1_HOTKEY_PROFILE4) == 4);
    CHECK(g7_keys_profile_hotkey(0u) == 0);
    CHECK(g7_keys_profile_hotkey(G7_KEY1_M) == 0);
    CHECK(g7_keys_profile_hotkey(G7_KEY1_TRIANGLE) == 0);
    CHECK(g7_keys_profile_hotkey(G7_KEY1_M | G7_KEY1_TRIANGLE | G7_KEY1_SQUARE) == 1);
    /* Physical label aliases compile and have the expected bits. */
    CHECK(G7_KEY1_L3 == G7_KEY1_BIT(6) && G7_ID_L3 == 7);
    CHECK(G7_KEY1_R3 == G7_KEY1_BIT(7) && G7_ID_R3 == 8);
    CHECK(G7_KEY1_M == G7_KEY1_BIT(22));

    printf("test_keys: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
