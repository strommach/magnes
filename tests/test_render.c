#include "render.h"
#include "test_harness.h"

#include <string.h>

static void extract_row_ascii(const mag_screen *scr, size_t row, char *out,
                              size_t cap) {
    size_t n = scr->width < cap - 1 ? scr->width : cap - 1;
    for (size_t c = 0; c < n; c++) {
        const mag_cell *cell = mag_screen_get_back(scr, row, c);
        out[c] = (cell != NULL && cell->cp >= 0x20 && cell->cp < 0x7f)
                     ? (char)cell->cp
                     : '?';
    }
    out[n] = '\0';
}

MAG_TEST(damage_driven_single_line_redraw_and_statusline) {
    mag_editor *ed = mag_editor_create(60, 12);
    mag_screen *scr = mag_screen_create(60, 14);
    mag_renderer r;
    mag_renderer_init(&r);

    MAG_ASSERT(ed != NULL && scr != NULL);
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "iline one<CR>line two<CR>line three<Esc>gg"),
        MAG_OK);

    /* Initial draw paints all 12 viewport rows. */
    mag_renderer_draw(&r, ed, scr);
    MAG_ASSERT_EQ_SIZE(r.last_rows_painted, 12);
    MAG_ASSERT_EQ_INT(scr->cursor_shape, MAG_CURSOR_BLOCK);

    char row0[64];
    char status[64];
    extract_row_ascii(scr, 0, row0, sizeof(row0));
    extract_row_ascii(scr, 12, status, sizeof(status));
    MAG_ASSERT(strstr(row0, "line one") != NULL);
    MAG_ASSERT(strstr(status, "NORMAL") != NULL);
    MAG_ASSERT(strstr(status, "[+]") != NULL);

    /* Second draw with zero changes paints 0 viewport rows! */
    mag_renderer_draw(&r, ed, scr);
    MAG_ASSERT_EQ_SIZE(r.last_rows_painted, 0);

    /* Single-character replace on line 1 repaints ONLY 1 row via ec_damage! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "rL"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    MAG_ASSERT_EQ_SIZE(r.last_rows_painted, 1);

    extract_row_ascii(scr, 0, row0, sizeof(row0));
    MAG_ASSERT(strstr(row0, "Line one") != NULL);

    /* Entering Insert mode switches cursor shape to BAR. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "i"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    MAG_ASSERT_EQ_INT(scr->cursor_shape, MAG_CURSOR_BAR);

    mag_screen_destroy(scr);
    mag_editor_destroy(ed);
}

MAG_TEST(floating_which_key_card_and_command_prompt_rendering) {
    mag_editor *ed = mag_editor_create(70, 16);
    mag_screen *scr = mag_screen_create(70, 18);
    mag_renderer r;
    mag_renderer_init(&r);

    MAG_ASSERT(ed != NULL && scr != NULL);

    /* Pressing 'g' shows the floating Kakoune which-key card with "goto". */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "g"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    MAG_ASSERT(r.last_which_key_visible);

    bool found_title = false;
    bool found_entry = false;
    char line[80];
    for (size_t row = 0; row < 16; row++) {
        extract_row_ascii(scr, row, line, sizeof(line));
        if (strstr(line, "goto") != NULL) {
            found_title = true;
        }
        if (strstr(line, "line start") != NULL) {
            found_entry = true;
        }
    }
    MAG_ASSERT(found_title);
    MAG_ASSERT(found_entry);

    /* Cancelling prefix dismisses which-key card cleanly. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Esc>"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    MAG_ASSERT(!r.last_which_key_visible);

    /* Entering command mode renders ':' prompt and places BAR cursor there. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, ":wq"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    extract_row_ascii(scr, 17, line, sizeof(line));
    MAG_ASSERT(strstr(line, ":wq") != NULL);
    MAG_ASSERT_EQ_SIZE(scr->cursor_row, 17);
    MAG_ASSERT_EQ_SIZE(scr->cursor_col, 3);
    MAG_ASSERT_EQ_INT(scr->cursor_shape, MAG_CURSOR_BAR);

    /* Multi-cursor statusline shows [primary/total sel] and updates on mn. */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "<Esc>ia<CR>b<CR>c<Esc>ggmjmj"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    extract_row_ascii(scr, 16, line, sizeof(line));
    MAG_ASSERT(strstr(line, "[1/3 sel]") != NULL);

    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "mn"), MAG_OK);
    mag_renderer_draw(&r, ed, scr);
    extract_row_ascii(scr, 16, line, sizeof(line));
    MAG_ASSERT(strstr(line, "[2/3 sel]") != NULL);

    mag_screen_destroy(scr);
    mag_editor_destroy(ed);
}

int main(void) {
    MAG_RUN_TEST(damage_driven_single_line_redraw_and_statusline);
    MAG_RUN_TEST(floating_which_key_card_and_command_prompt_rendering);
    MAG_TEST_SUMMARY();
}
