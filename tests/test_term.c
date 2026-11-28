#include "term.h"
#include "test_harness.h"

#include <string.h>

MAG_TEST(vt100_key_decoding) {
    mag_key key;
    size_t used = 0;

    /* Bare ESC needs timeout to disambiguate from CSI/Alt sequences. */
    const unsigned char esc[] = {0x1b};
    MAG_ASSERT(!mag_term_decode_key(esc, 1, false, &key, &used));
    MAG_ASSERT(mag_term_decode_key(esc, 1, true, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_special(MAG_KEY_ESC, 0)));
    MAG_ASSERT_EQ_SIZE(used, 1);

    /* Alt-pipe (<M-|>) for Kakoune pipe-run. */
    const unsigned char alt_pipe[] = {0x1b, '|'};
    MAG_ASSERT(mag_term_decode_key(alt_pipe, 2, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_char('|', MAG_MOD_ALT)));
    MAG_ASSERT_EQ_SIZE(used, 2);

    /* CSI arrows, PageDown, Shift-Tab, and Ctrl+Left. */
    const unsigned char up[] = {0x1b, '[', 'A'};
    MAG_ASSERT(mag_term_decode_key(up, 3, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_special(MAG_KEY_UP, 0)));
    MAG_ASSERT_EQ_SIZE(used, 3);

    const unsigned char pgdn[] = {0x1b, '[', '6', '~'};
    MAG_ASSERT(mag_term_decode_key(pgdn, 4, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_special(MAG_KEY_PAGE_DOWN, 0)));
    MAG_ASSERT_EQ_SIZE(used, 4);

    const unsigned char stab[] = {0x1b, '[', 'Z'};
    MAG_ASSERT(mag_term_decode_key(stab, 3, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_special(MAG_KEY_TAB, MAG_MOD_SHIFT)));

    const unsigned char ctrl_left[] = {0x1b, '[', '1', ';', '5', 'D'};
    MAG_ASSERT(mag_term_decode_key(ctrl_left, 6, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_special(MAG_KEY_LEFT, MAG_MOD_CTRL)));

    /* Ctrl-n (0x0e) and UTF-8 multi-byte codepoint ('λ' = 0xCE 0xBB). */
    const unsigned char ctrl_n[] = {0x0e};
    MAG_ASSERT(mag_term_decode_key(ctrl_n, 1, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_char('n', MAG_MOD_CTRL)));

    const unsigned char lambda[] = {0xce, 0xbb};
    MAG_ASSERT(!mag_term_decode_key(lambda, 1, false, &key, &used));
    MAG_ASSERT(mag_term_decode_key(lambda, 2, false, &key, &used));
    MAG_ASSERT(mag_key_equal(key, mag_key_char(0x03bbu, 0)));
    MAG_ASSERT_EQ_SIZE(used, 2);
}

MAG_TEST(screen_diff_emits_only_changed_cells) {
    mag_screen *scr = mag_screen_create(20, 5);
    MAG_ASSERT(scr != NULL);

    mag_strbuf out;
    mag_strbuf_init(&out);

    mag_style accent =
        mag_style_make(mag_rgb_make(249, 226, 175), mag_rgb_none(),
                       MAG_ATTR_BOLD);
    mag_screen_clear(scr, mag_style_default());
    MAG_ASSERT_EQ_SIZE(mag_screen_put_str(scr, 0, 0, 20, "hello", accent), 5);
    mag_screen_set_cursor(scr, 0, 5, true, MAG_CURSOR_BAR);

    /* First flush is full redraw and includes synchronized update + truecolor. */
    MAG_ASSERT_EQ_INT(mag_screen_render_diff(scr, &out), MAG_OK);
    MAG_ASSERT(strstr(out.data, "\x1b[?2026h") != NULL);
    MAG_ASSERT(strstr(out.data, "38;2;249;226;175") != NULL);
    MAG_ASSERT(strstr(out.data, "hello") != NULL);
    MAG_ASSERT(strstr(out.data, "\x1b[6 q") != NULL);

    size_t first_len = out.len;

    /* Second flush with no edits emits tiny diff (no cell redraws). */
    MAG_ASSERT_EQ_INT(mag_screen_render_diff(scr, &out), MAG_OK);
    MAG_ASSERT(out.len < first_len);
    MAG_ASSERT(strstr(out.data, "hello") == NULL);

    /* Modifying one cell emits only that coordinate + glyph. */
    mag_screen_put_cell(scr, 2, 3, 'X', mag_style_default());
    MAG_ASSERT_EQ_INT(mag_screen_render_diff(scr, &out), MAG_OK);
    MAG_ASSERT(strstr(out.data, "\x1b[3;4H") != NULL);
    MAG_ASSERT(strstr(out.data, "X") != NULL);

    mag_strbuf_free(&out);
    mag_screen_destroy(scr);
}

int main(void) {
    MAG_RUN_TEST(vt100_key_decoding);
    MAG_RUN_TEST(screen_diff_emits_only_changed_cells);
    MAG_TEST_SUMMARY();
}
