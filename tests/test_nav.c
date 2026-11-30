#include "nav.h"
#include "test_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_text_file(const char *path, const char *content) {
    FILE *fp = fopen(path, "wb");
    if (fp != NULL) {
        (void)fwrite(content, 1, strlen(content), fp);
        (void)fclose(fp);
    }
}

static void write_bin_file(const char *path, const char *bytes, size_t len) {
    FILE *fp = fopen(path, "wb");
    if (fp != NULL) {
        (void)fwrite(bytes, 1, len, fp);
        (void)fclose(fp);
    }
}

static void cleanup_test_workspace(const char *root) {
    char p[512];
    snprintf(p, sizeof(p), "%s/.gitignore", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/scratch.tmp", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/binary.dat", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/build/ignored.o", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/build", root);
    (void)rmdir(p);
    snprintf(p, sizeof(p), "%s/src/alpha_core.c", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/src/beta_nav.c", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/src", root);
    (void)rmdir(p);
    snprintf(p, sizeof(p), "%s/docs/notes.md", root);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/docs", root);
    (void)rmdir(p);
    (void)rmdir(root);
}

static void setup_test_workspace(char *root, size_t root_cap) {
    snprintf(root, root_cap, "/tmp/magnes_nav_ws_%ld", (long)getpid());
    cleanup_test_workspace(root);
    (void)mkdir(root, 0755);

    char p[512];
    snprintf(p, sizeof(p), "%s/src", root);
    (void)mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/docs", root);
    (void)mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/build", root);
    (void)mkdir(p, 0755);

    snprintf(p, sizeof(p), "%s/.gitignore", root);
    write_text_file(p, "# comment\nbuild/\n*.tmp\n");

    snprintf(p, sizeof(p), "%s/build/ignored.o", root);
    write_text_file(p, "needle_777 should be ignored\n");

    snprintf(p, sizeof(p), "%s/scratch.tmp", root);
    write_text_file(p, "needle_888 temp ignored\n");

    snprintf(p, sizeof(p), "%s/binary.dat", root);
    const char bin_payload[] = {'\x7f', 'E', 'L', 'F', '\0', 'n', 'e', 'e',
                                'd',    'l', 'e', '_', '9',  '9', '9', '\n'};
    write_bin_file(p, bin_payload, sizeof(bin_payload));

    snprintf(p, sizeof(p), "%s/src/alpha_core.c", root);
    write_text_file(p, "int alpha_init(void) {\n"
                       "    int x = needle_42;\n"
                       "    return x + target_symbol;\n"
                       "}\n");

    snprintf(p, sizeof(p), "%s/src/beta_nav.c", root);
    write_text_file(p, "/* beta navigation helper */\n"
                       "void beta_picker(void) {\n"
                       "    /* [unclosed literal test */\n"
                       "    int y = target_symbol;\n"
                       "}\n");

    snprintf(p, sizeof(p), "%s/docs/notes.md", root);
    write_text_file(p, "# Workspace Notes\nRemember needle_100!\n");
}

MAG_TEST(parse_vimgrep_and_buffer_choices) {
    char path[256];
    size_t line = 0;
    size_t col = 0;

    MAG_ASSERT(mag_nav_parse_vimgrep(
        "src/editor.c:42:9:int main(void) { return 0:1; }\n", path,
        sizeof(path), &line, &col));
    MAG_ASSERT_STR_EQ(path, "src/editor.c");
    MAG_ASSERT_EQ_SIZE(line, 42);
    MAG_ASSERT_EQ_SIZE(col, 9);

    /* Path with spaces & missing column defaults col to 1. */
    MAG_ASSERT(mag_nav_parse_vimgrep("my dir/file.txt:7:hello world\n", path,
                                     sizeof(path), &line, &col));
    MAG_ASSERT_STR_EQ(path, "my dir/file.txt");
    MAG_ASSERT_EQ_SIZE(line, 7);
    MAG_ASSERT_EQ_SIZE(col, 1);

    MAG_ASSERT(!mag_nav_parse_vimgrep("not a grep match", path, sizeof(path),
                                      &line, &col));

    /* Buffer picker Enter vs Ctrl-D parsing. */
    uint64_t id = 0;
    bool del = false;
    MAG_ASSERT(mag_nav_parse_buffer_choice("\n3\t[+] src/nav.c (120L)\n", &id,
                                           &del));
    MAG_ASSERT_EQ_INT((long long)id, 3);
    MAG_ASSERT(!del);

    MAG_ASSERT(mag_nav_parse_buffer_choice("ctrl-d\n5\t    README.md (29L)\n",
                                           &id, &del));
    MAG_ASSERT_EQ_INT((long long)id, 5);
    MAG_ASSERT(del);
}

MAG_TEST(builtin_file_finder_gitignore_and_fuzzy_narrowing) {
    char root[256];
    setup_test_workspace(root, sizeof(root));

    mag_editor *ed = mag_editor_create(100, 30);
    MAG_ASSERT(ed != NULL);

    mag_nav_ctx nav_ctx;
    mag_nav_init(&nav_ctx);
    nav_ctx.root_dir = root;
    mag_nav_attach(ed, &nav_ctx);

    /* <Space>f opens builtin file finder and respects .gitignore. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>f"), MAG_OK);
    MAG_ASSERT(mag_nav_is_open(ed));
    MAG_ASSERT_EQ_INT((long long)mag_nav_picker_kind(ed), MAG_PICKER_FILES);

    /* Should include .gitignore, binary.dat, docs/notes.md, src/alpha_core.c,
     * src/beta_nav.c (5 files), excluding build/ignored.o and scratch.tmp. */
    size_t total = mag_nav_picker_total_count(ed);
    MAG_ASSERT_EQ_SIZE(total, 5);
    for (size_t i = 0; i < total; i++) {
        mag_picker_row row;
        MAG_ASSERT(mag_nav_picker_get_row(ed, i, &row));
        MAG_ASSERT(strstr(row.text, "ignored.o") == NULL);
        MAG_ASSERT(strstr(row.text, "scratch.tmp") == NULL);
    }

    /* Incremental fuzzy narrowing: type "b", then "nav". */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "bnav"), MAG_OK);
    MAG_ASSERT(mag_nav_picker_match_count(ed) >= 1);

    mag_picker_row top;
    MAG_ASSERT(mag_nav_picker_get_row(ed, 0, &top));
    MAG_ASSERT_STR_EQ(top.text, "src/beta_nav.c");
    MAG_ASSERT(top.hl_count >= 4);

    /* Preview loads selected file cleanly. */
    const mag_picker_preview *pv = mag_nav_picker_get_preview(ed);
    MAG_ASSERT(pv != NULL);
    MAG_ASSERT_STR_EQ(pv->title, "src/beta_nav.c");
    MAG_ASSERT(pv->line_count >= 3);
    MAG_ASSERT(strstr(pv->lines[0], "beta navigation") != NULL);

    /* <CR> opens the selected file and closes the picker. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<CR>"), MAG_OK);
    MAG_ASSERT(!mag_nav_is_open(ed));
    MAG_ASSERT(strstr(mag_buffer_display_name(mag_editor_current_buf(ed)),
                      "beta_nav.c") != NULL);

    /* <Esc> cancels without error. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>f<Esc>"), MAG_OK);
    MAG_ASSERT(!mag_nav_is_open(ed));
    MAG_ASSERT(!ed->status_is_error);

    mag_editor_destroy(ed);
    mag_nav_cleanup(&nav_ctx);
    cleanup_test_workspace(root);
}

MAG_TEST(builtin_live_grep_regex_fallback_and_jump) {
    char root[256];
    setup_test_workspace(root, sizeof(root));

    mag_editor *ed = mag_editor_create(100, 30);
    MAG_ASSERT(ed != NULL);

    mag_nav_ctx nav_ctx;
    mag_nav_init(&nav_ctx);
    nav_ctx.root_dir = root;
    mag_nav_attach(ed, &nav_ctx);

    /* <Space>/ opens builtin Rigel live grep with 0 hits before typing. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>/"), MAG_OK);
    MAG_ASSERT(mag_nav_is_open(ed));
    MAG_ASSERT_EQ_INT((long long)mag_nav_picker_kind(ed), MAG_PICKER_GREP);
    MAG_ASSERT_EQ_SIZE(mag_nav_picker_match_count(ed), 0);

    /* Regex search skips ignored & binary files and finds both text hits. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "needle_[0-9]+"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_nav_picker_match_count(ed), 2);

    mag_picker_row hit0;
    MAG_ASSERT(mag_nav_picker_get_row(ed, 0, &hit0));
    MAG_ASSERT(hit0.prefix != NULL);
    MAG_ASSERT(hit0.hl_span_end > hit0.hl_span_start);

    /* Incomplete regex falls back to literal match cleanly with notice. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<C-u>[unclosed"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_nav_picker_match_count(ed), 1);
    bool is_err = true;
    const char *notice = mag_nav_picker_notice(ed, &is_err);
    MAG_ASSERT(notice != NULL);
    MAG_ASSERT(!is_err);
    MAG_ASSERT_STR_EQ(notice, "[literal]");

    /* Search target_symbol (2 hits across alpha_core.c & beta_nav.c),
     * move down with <C-n> to second hit, verify preview focus line, jump! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<C-u>target_symbol"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_nav_picker_match_count(ed), 2);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<C-n>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_nav_picker_selected(ed), 1);

    const mag_picker_preview *pv = mag_nav_picker_get_preview(ed);
    MAG_ASSERT(pv != NULL);
    MAG_ASSERT_EQ_SIZE(pv->focus_line_1based, 4);

    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<CR>"), MAG_OK);
    MAG_ASSERT(!mag_nav_is_open(ed));

    mag_buffer *cur = mag_editor_current_buf(ed);
    MAG_ASSERT(strstr(mag_buffer_display_name(cur), "beta_nav.c") != NULL);
    ec_pos pos;
    MAG_ASSERT_EQ_INT(
        ec_doc_byte_to_pos(cur->doc, ec_sel_get(cur->sel, 0).head, &pos),
        EC_OK);
    MAG_ASSERT_EQ_SIZE(pos.line, 3); /* 1-based line 4 -> 0-based line 3 */
    MAG_ASSERT_EQ_SIZE(pos.col, 12); /* "    int y = target_symbol;" -> col 12 */

    mag_editor_destroy(ed);
    mag_nav_cleanup(&nav_ctx);
    cleanup_test_workspace(root);
}

MAG_TEST(builtin_mru_buffer_switcher_and_ctrl_d_close) {
    mag_editor *ed = mag_editor_create(100, 30);
    MAG_ASSERT(ed != NULL);

    mag_nav_ctx nav_ctx;
    mag_nav_init(&nav_ctx);
    mag_nav_attach(ed, &nav_ctx);

    mag_buffer *b_alpha = mag_bufmgr_new_empty(ed->bufmgr, "alpha.c", false);
    mag_buffer *b_dirty = mag_bufmgr_new_empty(ed->bufmgr, "dirty.txt", false);
    mag_buffer *b_notes = mag_bufmgr_new_empty(ed->bufmgr, "notes.md", false);
    MAG_ASSERT(b_alpha != NULL && b_dirty != NULL && b_notes != NULL);
    MAG_ASSERT_EQ_INT(ec_doc_insert(b_dirty->doc, 0, "unsaved\n", 8), EC_OK);
    MAG_ASSERT(mag_buffer_is_dirty(b_dirty));

    /* Switch to alpha.c via fuzzy filter in <Space>b. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>balpha<CR>"), MAG_OK);
    MAG_ASSERT(!mag_nav_is_open(ed));
    MAG_ASSERT(mag_editor_current_buf(ed)->id == b_alpha->id);

    /* Attempt <C-d> on dirty buffer -> stays open with dirty error notice. */
    size_t before = mag_bufmgr_count(ed->bufmgr);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>bdirty<C-d>"), MAG_OK);
    MAG_ASSERT(mag_nav_is_open(ed));
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(ed->bufmgr), before);
    bool is_err = false;
    const char *notice = mag_nav_picker_notice(ed, &is_err);
    MAG_ASSERT(notice != NULL && is_err);

    /* Clear query, filter notes.md, <C-d> closes it cleanly in-place. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<C-u>notes<C-d><Esc>"), MAG_OK);
    MAG_ASSERT(!mag_nav_is_open(ed));
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(ed->bufmgr), before - 1);

    mag_editor_destroy(ed);
    mag_nav_cleanup(&nav_ctx);
}

int main(void) {
    MAG_RUN_TEST(parse_vimgrep_and_buffer_choices);
    MAG_RUN_TEST(builtin_file_finder_gitignore_and_fuzzy_narrowing);
    MAG_RUN_TEST(builtin_live_grep_regex_fallback_and_jump);
    MAG_RUN_TEST(builtin_mru_buffer_switcher_and_ctrl_d_close);
    MAG_TEST_SUMMARY();
}
