#include "keymap.h"
#include "test_harness.h"

MAG_TEST(key_notation_parse_and_format) {
    mag_key keys[8];
    size_t len = 0;
    char label[24];

    MAG_ASSERT_EQ_INT(mag_key_parse_seq("<Space>f", keys, 8, &len), MAG_OK);
    MAG_ASSERT_EQ_SIZE(len, 2);
    MAG_ASSERT(mag_key_equal(keys[0], mag_key_char(' ', 0)));
    MAG_ASSERT(mag_key_equal(keys[1], mag_key_char('f', 0)));

    mag_key_format(keys[0], label, sizeof(label));
    MAG_ASSERT_STR_EQ(label, "<Space>");

    MAG_ASSERT_EQ_INT(mag_key_parse_seq("<C-n><M-|><S-Tab><CR><Esc>", keys, 8,
                                        &len),
                      MAG_OK);
    MAG_ASSERT_EQ_SIZE(len, 5);
    MAG_ASSERT(mag_key_equal(keys[0], mag_key_char('n', MAG_MOD_CTRL)));
    MAG_ASSERT(mag_key_equal(keys[1], mag_key_char('|', MAG_MOD_ALT)));
    MAG_ASSERT(
        mag_key_equal(keys[2], mag_key_special(MAG_KEY_TAB, MAG_MOD_SHIFT)));
    MAG_ASSERT(mag_key_equal(keys[3], mag_key_special(MAG_KEY_ENTER, 0)));
    MAG_ASSERT(mag_key_equal(keys[4], mag_key_special(MAG_KEY_ESC, 0)));

    mag_key_format(keys[0], label, sizeof(label));
    MAG_ASSERT_STR_EQ(label, "<C-n>");
    mag_key_format(keys[1], label, sizeof(label));
    MAG_ASSERT_STR_EQ(label, "<M-|>");
    mag_key_format(keys[2], label, sizeof(label));
    MAG_ASSERT_STR_EQ(label, "<S-Tab>");
}

MAG_TEST(trie_lookup_and_which_key_introspection) {
    mag_keymap *km = mag_keymap_create();
    MAG_ASSERT(km != NULL);

    MAG_ASSERT_EQ_INT(
        mag_keymap_set_group_desc(km, MAG_MODE_NORMAL, "g", "goto"), MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_keymap_bind_action(km, MAG_MODE_NORMAL, "gh", 10, "line start"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_keymap_bind_action(km, MAG_MODE_NORMAL, "gl", 11, "line end"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_keymap_bind_action(km, MAG_MODE_NORMAL, "gg", 12, "file top"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_keymap_bind_action(km, MAG_MODE_NORMAL, "ge", 13, "file end"),
        MAG_OK);

    MAG_ASSERT_EQ_INT(
        mag_keymap_set_group_desc(km, MAG_MODE_NORMAL, "<Space>", "leader"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_keymap_bind_command(km, MAG_MODE_NORMAL, "<Space>w", "w", "save"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_keymap_bind_lua(km, MAG_MODE_NORMAL, "<Space>p", 77, "plugin"),
        MAG_OK);

    mag_key prefix[2];
    size_t plen = 0;
    mag_binding bind;
    const char *gdesc = NULL;

    MAG_ASSERT_EQ_INT(mag_key_parse_seq("g", prefix, 2, &plen), MAG_OK);
    MAG_ASSERT_EQ_INT(mag_keymap_lookup(km, MAG_MODE_NORMAL, prefix, plen,
                                        &bind, &gdesc),
                      MAG_KM_PREFIX);
    MAG_ASSERT_STR_EQ(gdesc, "goto");

    /* which-key returns sorted children under 'g'. */
    mag_which_key_entry entries[8];
    size_t count =
        mag_keymap_which_key(km, MAG_MODE_NORMAL, prefix, plen, entries, 8);
    MAG_ASSERT_EQ_SIZE(count, 4);
    MAG_ASSERT_STR_EQ(entries[0].label, "e");
    MAG_ASSERT_STR_EQ(entries[0].desc, "file end");
    MAG_ASSERT_STR_EQ(entries[1].label, "g");
    MAG_ASSERT_STR_EQ(entries[1].desc, "file top");
    MAG_ASSERT_STR_EQ(entries[2].label, "h");
    MAG_ASSERT_STR_EQ(entries[2].desc, "line start");
    MAG_ASSERT_STR_EQ(entries[3].label, "l");
    MAG_ASSERT_STR_EQ(entries[3].desc, "line end");

    /* Exact match lookup for command and lua bindings. */
    MAG_ASSERT_EQ_INT(mag_key_parse_seq("<Space>w", prefix, 2, &plen), MAG_OK);
    MAG_ASSERT_EQ_INT(mag_keymap_lookup(km, MAG_MODE_NORMAL, prefix, plen,
                                        &bind, NULL),
                      MAG_KM_EXACT);
    MAG_ASSERT_EQ_INT(bind.kind, MAG_BIND_COMMAND);
    MAG_ASSERT_STR_EQ(bind.cmd, "w");

    MAG_ASSERT_EQ_INT(mag_key_parse_seq("<Space>p", prefix, 2, &plen), MAG_OK);
    MAG_ASSERT_EQ_INT(mag_keymap_lookup(km, MAG_MODE_NORMAL, prefix, plen,
                                        &bind, NULL),
                      MAG_KM_EXACT);
    MAG_ASSERT_EQ_INT(bind.kind, MAG_BIND_LUA);
    MAG_ASSERT_EQ_INT(bind.lua_ref, 77);

    /* Mode isolation: INSERT mode does not see NORMAL bindings. */
    MAG_ASSERT_EQ_INT(mag_keymap_lookup(km, MAG_MODE_INSERT, prefix, plen,
                                        &bind, NULL),
                      MAG_KM_NOMATCH);

    /* Unbinding prunes leaf cleanly. */
    MAG_ASSERT_EQ_INT(mag_keymap_unbind(km, MAG_MODE_NORMAL, "ge"), MAG_OK);
    MAG_ASSERT_EQ_INT(mag_key_parse_seq("g", prefix, 2, &plen), MAG_OK);
    MAG_ASSERT_EQ_SIZE(
        mag_keymap_which_key(km, MAG_MODE_NORMAL, prefix, plen, entries, 8), 3);

    mag_keymap_destroy(km);
}

int main(void) {
    MAG_RUN_TEST(key_notation_parse_and_format);
    MAG_RUN_TEST(trie_lookup_and_which_key_introspection);
    MAG_TEST_SUMMARY();
}
