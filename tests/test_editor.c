#include "editor.h"
#include "test_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *copy_doc_str(const mag_editor *ed) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    size_t len = ec_doc_byte_len(buf->doc);
    char *s = (char *)malloc(len + 1);
    if (s == NULL) {
        return NULL;
    }
    (void)ec_doc_copy(buf->doc, 0, s, len);
    s[len] = '\0';
    return s;
}

MAG_TEST(insert_undo_redo_and_ergonomic_motions) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);

    /* Insert two lines in one insert session -> single atomic undo! */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "i  alpha beta<CR>gamma delta<Esc>"), MAG_OK);
    MAG_ASSERT_EQ_INT(ed->mode, MAG_MODE_NORMAL);

    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "  alpha beta\ngamma delta");
    free(text);

    /* u undoes the entire insert session; U redoes it (ergonomic symmetry). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "u"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_doc_byte_len(mag_editor_current_buf(ed)->doc), 0);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "U"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "  alpha beta\ngamma delta");
    free(text);

    /* Goto motions: gg (top), gs (first non-blank), gl (line end), gh (start). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "gggs"), MAG_OK);
    mag_buffer *buf = mag_editor_current_buf(ed);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 2); /* 'a' of alpha */

    /* Y yanks to EOL (consistent with D and C). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "Y"), MAG_OK);
    MAG_ASSERT_STR_EQ(ed->reg_data, "alpha beta");

    /* d + word motion deletes "alpha ". */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "dw"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "  beta\ngamma delta");
    free(text);

    /* ge jumps to last line, gl to EOL, C changes to EOL. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "gewComega<Esc>"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "  beta\ngamma omega");
    free(text);

    mag_editor_destroy(ed);
}

MAG_TEST(kakoune_line_select_and_multi_cursor) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);

    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "ione<CR>two<CR>three<CR>four<Esc>gg"),
        MAG_OK);

    /* X selects line 1, pressing X again extends to line 2, d deletes both. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "XXd"), MAG_OK);
    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "three\nfour");
    free(text);

    /* Paste linewise after line 1. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "p"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "three\none\ntwo\nfour");
    free(text);

    /* Classic Vim 'x' deletes character under cursor (supports counts). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "gg2x"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "ree\none\ntwo\nfour");
    free(text);

    /* Multi-cursor <C-n> selects word, adds next match, and replaces both! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ggXXXXd"), MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "ifoo bar foo baz<Esc>gh<C-n><C-n>cqux<Esc>"),
        MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "qux bar qux baz");
    free(text);

    mag_editor_destroy(ed);
}

MAG_TEST(find_char_search_which_key_and_ex_commands) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);

    /* Prefix key activates live which-key introspection. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>"), MAG_OK);
    mag_which_key_entry wk[16];
    const char *title = NULL;
    size_t wk_cnt = mag_editor_which_key(ed, wk, 16, &title);
    MAG_ASSERT(wk_cnt >= 5);
    MAG_ASSERT_STR_EQ(title, "leader");

    /* <Esc> clears pending prefix cleanly. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Esc>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_editor_which_key(ed, wk, 16, &title), 0);

    /* Insert text, test f{c} + ; repeat + search /pattern<CR> + n. */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "ia-b-c-d<CR>hello world hello<Esc>gg"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "f-;"), MAG_OK);
    mag_buffer *buf = mag_editor_current_buf(ed);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 3); /* second '-' */

    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "/hello<CR>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 8);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "n"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 20);
    MAG_ASSERT_EQ_SIZE(ec_marks_count(buf->marks), 2);

    /* Ex commands: :w path, :q guard, :wq. */
    char path[256];
    snprintf(path, sizeof(path), "/tmp/magnes_editor_test_%ld.txt",
             (long)getpid());
    (void)unlink(path);

    /* Unsaved buffer blocks :q cleanly. */
    MAG_ASSERT_EQ_INT(mag_editor_exec_command(ed, "q"), MAG_ERR_DIRTY);
    MAG_ASSERT(!ed->should_quit);

    char wcmd[300];
    snprintf(wcmd, sizeof(wcmd), "w %s", path);
    MAG_ASSERT_EQ_INT(mag_editor_exec_command(ed, wcmd), MAG_OK);
    MAG_ASSERT(!mag_buffer_is_dirty(buf));

    MAG_ASSERT_EQ_INT(mag_editor_exec_command(ed, "q"), MAG_OK);
    MAG_ASSERT(ed->should_quit);

    mag_editor_destroy(ed);
    (void)unlink(path);
}

MAG_TEST(motions_and_which_key_text_objects) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);

    /* Text objects: diw, ci", di(, da{, viw, plus live which-key on 'di'. */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(
            ed, "ifn(\"hello \\\"world\\\"\", (a + (b * c))) { ok }<Esc>gg"),
        MAG_OK);

    /* Pressing 'di' surfaces the "inside" which-key menu automatically! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "di"), MAG_OK);
    mag_which_key_entry wk[32];
    const char *title = NULL;
    size_t wk_cnt = mag_editor_which_key(ed, wk, 32, &title);
    MAG_ASSERT(wk_cnt >= 10);
    MAG_ASSERT_STR_EQ(title, "inside");

    /* Complete 'di"' -> deletes inside double quotes (handles escaped \"). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "\""), MAG_OK);
    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "fn(\"\", (a + (b * c))) { ok }");
    free(text);

    /* Jump to nested '(' via f( and change inner parens with ci(. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ghf(f(ci(42<Esc>"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "fn(\"\", (42)) { ok }");
    free(text);

    /* Delete around braces with da{. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "f{da{"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "fn(\"\", (42)) ");
    free(text);

    /* Matching bracket '%' jumps between outer '(' and ')'. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ghf(%"), MAG_OK);
    mag_buffer *buf = mag_editor_current_buf(ed);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 11); /* matching ')' */

    /* WORD motion 'W', paragraph '}', and word search '*' / '#'. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ggdd"), MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(
            ed, "ifoo->bar baz<CR>foo->bar<CR><CR>para2 word<Esc>gg"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "W"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 9); /* 'b' of baz */

    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "gg*"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 13); /* second 'foo' */

    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "gg}jdiw"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "foo->bar baz\nfoo->bar\n\n word");
    free(text);

    mag_editor_destroy(ed);
}

MAG_TEST(first_class_multicursor_spawn_cycle_prune_and_edit) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);
    mag_buffer *buf = mag_editor_current_buf(ed);

    /* 'm' prefix shows the live "multicursor" which-key menu. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "m"), MAG_OK);
    mag_which_key_entry wk[16];
    const char *title = NULL;
    MAG_ASSERT_EQ_SIZE(mag_editor_which_key(ed, wk, 16, &title), 10);
    MAG_ASSERT_STR_EQ(title, "multicursor");
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Esc>"), MAG_OK);

    /* Create 4 lines, spawn 2 cursors below (mj mj), prepend "- " to all 3! */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "ione<CR>two<CR>three<CR>four<Esc>gg"), MAG_OK);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "mjmj"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    MAG_ASSERT_EQ_SIZE(ec_sel_primary_index(buf->sel), 0);

    /* Move all 3 cursors right, then insert at line start ('I') + append ('A'). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "I- <Esc>A!<Esc>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3); /* preserved on Insert <Esc> */

    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "- one!\n- two!\n- three!\nfour");
    free(text);

    /* Cycle primary (mn/mp), drop last (ml), drop first (mf), keep primary (m,). */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "mn"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_primary_index(buf->sel), 1);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "mp"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_primary_index(buf->sel), 0);

    /* Add cursor above from line 4 using <M-k>. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "m,"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 1);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ge<M-k>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 2);
    MAG_ASSERT_EQ_SIZE(ec_sel_primary_index(buf->sel), 1);

    /* Drop first cursor (mf) leaves only the bottom cursor. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "mf"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 1);

    /* m* spawns cursors on ALL occurrences of word under cursor, md drops primary,
     * ml drops last, and remaining matches edit atomically! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ggXXXXd"), MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "ifoo x foo y foo z foo<Esc>gg"), MAG_OK);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "m*"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 4);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "mlmd"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 2);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "cBAR<Esc>"), MAG_OK);

    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "foo x BAR y BAR z foo");
    free(text);

    mag_editor_destroy(ed);
}

MAG_TEST(multicursor_visual_select_text_objects_and_operators) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);
    mag_buffer *buf = mag_editor_current_buf(ed);

    /* 1. Visual select from EVERY cursor ('v' + 'e' + 'd') keeps all cursors! */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(
            ed, "ialpha 1<CR>beta 2<CR>gamma 3<Esc>ggmjmjve"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(ed->mode, MAG_MODE_SELECT);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);

    /* <Esc> from Select returns to Normal while keeping all 3 cursors alive! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Esc>"), MAG_OK);
    MAG_ASSERT_EQ_INT(ed->mode, MAG_MODE_NORMAL);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);

    /* Visual select again with 'ghve' and delete across all 3 cursors. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ghved"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, " 1\n 2\n 3");
    free(text);

    /* Single 'u' undoes all 3 deletions atomically AND keeps cursors! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "u"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "alpha 1\nbeta 2\ngamma 3");
    free(text);

    /* 2. 'diw' across all 3 cursors deletes each word and keeps all cursors! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ghdiw"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, " 1\n 2\n 3");
    free(text);

    /* 3. 'ce' across all 3 cursors changes each word and types at all 3! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ughceITEM<Esc>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "ITEM 1\nITEM 2\nITEM 3");
    free(text);

    /* 4. 'ci"' across all 3 cursors, plus 'r' replace & 'D' delete to EOL! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Esc>ggXXXd"), MAG_OK);
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(
            ed, "ia=\"old1\";<CR>b=\"old2\";<CR>c=\"old3\";<Esc>ggmjmj"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ci\"ok<Esc>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "a=\"ok\";\nb=\"ok\";\nc=\"ok\";");
    free(text);

    /* 'f;' + 'r,' replaces ';' with ',' at all 3 cursors! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "f;r,"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "a=\"ok\",\nb=\"ok\",\nc=\"ok\",");
    free(text);

    /* 'viw' selects inner word at all 3 cursors simultaneously! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "ghviwd"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(ec_sel_count(buf->sel), 3);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "=\"ok\",\n=\"ok\",\n=\"ok\",");
    free(text);

    mag_editor_destroy(ed);
}

int main(void) {
    MAG_RUN_TEST(insert_undo_redo_and_ergonomic_motions);
    MAG_RUN_TEST(kakoune_line_select_and_multi_cursor);
    MAG_RUN_TEST(find_char_search_which_key_and_ex_commands);
    MAG_RUN_TEST(motions_and_which_key_text_objects);
    MAG_RUN_TEST(first_class_multicursor_spawn_cycle_prune_and_edit);
    MAG_RUN_TEST(multicursor_visual_select_text_objects_and_operators);
    MAG_TEST_SUMMARY();
}
