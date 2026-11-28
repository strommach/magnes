#include "nav.h"
#include "test_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct fake_picker_state {
    const char *reply;
    int exit_code;
    char last_stdin[1024];
    char last_cmd[512];
} fake_picker_state;

static mag_status fake_picker(const char *shell_cmd, const char *stdin_data,
                              size_t stdin_len, mag_strbuf *out_selected,
                              int *out_exit_code, void *ctx) {
    fake_picker_state *st = (fake_picker_state *)ctx;
    snprintf(st->last_cmd, sizeof(st->last_cmd), "%s",
             shell_cmd ? shell_cmd : "");
    size_t copy_len = stdin_len < sizeof(st->last_stdin) - 1
                          ? stdin_len
                          : sizeof(st->last_stdin) - 1;
    if (stdin_data != NULL && copy_len > 0) {
        memcpy(st->last_stdin, stdin_data, copy_len);
    }
    st->last_stdin[copy_len] = '\0';

    mag_strbuf_clear(out_selected);
    if (st->reply != NULL) {
        (void)mag_strbuf_append_str(out_selected, st->reply);
    }
    *out_exit_code = st->exit_code;
    return MAG_OK;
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

MAG_TEST(nav_files_grep_and_mru_buffers_end_to_end) {
    char path[256];
    snprintf(path, sizeof(path), "/tmp/magnes_nav_test_%ld.txt",
             (long)getpid());
    FILE *fp = fopen(path, "wb");
    MAG_ASSERT(fp != NULL);
    fputs("first line\nsecond target line\nthird line\n", fp);
    fclose(fp);

    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);

    fake_picker_state fp_state;
    memset(&fp_state, 0, sizeof(fp_state));

    mag_nav_ctx nav_ctx;
    memset(&nav_ctx, 0, sizeof(nav_ctx));
    nav_ctx.custom_picker = fake_picker;
    nav_ctx.custom_ctx = &fp_state;
    mag_nav_attach(ed, &nav_ctx);

    /* <Space>f opens selected file cleanly. */
    char file_reply[300];
    snprintf(file_reply, sizeof(file_reply), "%s\n", path);
    fp_state.reply = file_reply;
    fp_state.exit_code = 0;
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>f"), MAG_OK);
    MAG_ASSERT_STR_EQ(mag_buffer_display_name(mag_editor_current_buf(ed)),
                      path);

    /* <Space>/ parses vimgrep file:line:col and jumps directly to offset! */
    char grep_reply[320];
    snprintf(grep_reply, sizeof(grep_reply),
             "%s:2:8:second target line\n", path);
    fp_state.reply = grep_reply;
    fp_state.exit_code = 0;
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>/"), MAG_OK);

    mag_buffer *cur = mag_editor_current_buf(ed);
    ec_pos pos;
    MAG_ASSERT_EQ_INT(
        ec_doc_byte_to_pos(cur->doc, ec_sel_get(cur->sel, 0).head, &pos),
        EC_OK);
    MAG_ASSERT_EQ_SIZE(pos.line, 1); /* 1-based line 2 -> 0-based line 1 */
    MAG_ASSERT_EQ_SIZE(pos.col, 7);  /* 1-based col 8 -> 0-based col 7 ('t') */

    /* <Space>b lists buffers in MRU order and switches on Enter. */
    uint64_t opened_id = cur->id;
    mag_buffer *other = mag_bufmgr_new_empty(ed->bufmgr, "notes.md", false);
    MAG_ASSERT(other != NULL);
    MAG_ASSERT(mag_editor_current_buf(ed) == other);

    char switch_reply[128];
    snprintf(switch_reply, sizeof(switch_reply), "\n%llu\t    %s (4L)\n",
             (unsigned long long)opened_id, path);
    fp_state.reply = switch_reply;
    fp_state.exit_code = 0;
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>b"), MAG_OK);
    MAG_ASSERT(strstr(fp_state.last_stdin, "notes.md") != NULL);
    MAG_ASSERT(mag_editor_current_buf(ed)->id == opened_id);

    /* <Space>b with Ctrl-D closes the chosen buffer cleanly. */
    char del_reply[128];
    snprintf(del_reply, sizeof(del_reply), "ctrl-d\n%llu\t    notes.md (1L)\n",
             (unsigned long long)other->id);
    fp_state.reply = del_reply;
    fp_state.exit_code = 0;
    size_t before_cnt = mag_bufmgr_count(ed->bufmgr);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>b"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(ed->bufmgr), before_cnt - 1);

    /* Esc cancel (exit 130) leaves editor untouched with no error. */
    fp_state.reply = "";
    fp_state.exit_code = 130;
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>f"), MAG_OK);
    MAG_ASSERT(!ed->status_is_error);

    mag_editor_destroy(ed);
    (void)unlink(path);
}

int main(void) {
    MAG_RUN_TEST(parse_vimgrep_and_buffer_choices);
    MAG_RUN_TEST(nav_files_grep_and_mru_buffers_end_to_end);
    MAG_TEST_SUMMARY();
}
