#include "pipe.h"
#include "test_harness.h"

#include <stdlib.h>
#include <string.h>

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

MAG_TEST(pipe_large_payload_deadlock_free_and_early_sigpipe) {
    /* 512 KB exceeds typical 64 KB OS pipe buffers by 8x -> would deadlock
     * without non-blocking poll() multiplexing of stdin writes & stdout reads. */
    const size_t payload_len = 512 * 1024;
    char *payload = (char *)malloc(payload_len);
    MAG_ASSERT(payload != NULL);
    for (size_t i = 0; i < payload_len; i++) {
        payload[i] = (i % 64 == 63) ? '\n' : 'a';
    }

    mag_pipe_result res;
    mag_pipe_result_init(&res);
    MAG_ASSERT_EQ_INT(mag_pipe_run("tr a A", payload, payload_len, &res),
                      MAG_OK);
    MAG_ASSERT_EQ_INT(res.exit_code, 0);
    MAG_ASSERT_EQ_SIZE(res.stdout_buf.len, payload_len);
    MAG_ASSERT_EQ_INT(res.stdout_buf.data[0], 'A');
    MAG_ASSERT_EQ_INT(res.stdout_buf.data[63], '\n');
    MAG_ASSERT_EQ_INT(res.stdout_buf.data[payload_len - 2], 'A');

    /* Child closes stdin early (head -n 1): must handle EPIPE/SIGPIPE cleanly. */
    MAG_ASSERT_EQ_INT(mag_pipe_run("head -n 1", payload, payload_len, &res),
                      MAG_OK);
    MAG_ASSERT_EQ_INT(res.exit_code, 0);
    MAG_ASSERT_EQ_SIZE(res.stdout_buf.len, 64);

    mag_pipe_result_free(&res);
    free(payload);
}

MAG_TEST(pipe_multi_cursor_atomic_filter_and_error_rollback) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);
    mag_pipe_attach(ed);

    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "ialpha beta alpha gamma alpha<Esc>gh"),
        MAG_OK);

    /* Select all 3 occurrences of "alpha" with <C-n> and pipe through tr! */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "<C-n><C-n><C-n>|tr a-z A-Z<CR>"), MAG_OK);
    MAG_ASSERT(!ed->status_is_error);

    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "ALPHA beta ALPHA gamma ALPHA");
    free(text);

    /* Single undo reverses ALL 3 multi-cursor replacements atomically! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "u"), MAG_OK);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "alpha beta alpha gamma alpha");
    free(text);

    /* Non-zero exit code preserves buffer untouched and reports stderr. */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "x|echo boom >&2; exit 42<CR>"), MAG_OK);
    MAG_ASSERT(ed->status_is_error);
    MAG_ASSERT(strstr(ed->status_msg, "boom") != NULL);
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "alpha beta alpha gamma alpha");
    free(text);

    mag_editor_destroy(ed);
}

MAG_TEST(pipe_insert_and_scratch_run) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);
    mag_pipe_attach(ed);

    /* ! inserts stdout at cursor without clobbering existing content. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "!printf 'hello world'<CR>"),
                      MAG_OK);
    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "hello world");
    free(text);

    /* <M-|> short single-line output goes to statusline without changing buf. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<M-|>wc -w<CR>"), MAG_OK);
    MAG_ASSERT(!ed->status_is_error);
    MAG_ASSERT(strstr(ed->status_msg, "2") != NULL);
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(ed->bufmgr), 1);

    /* <M-|> multi-line output opens *shell* scratch buffer without mutating buf. */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "<M-|>printf 'r1\\nr2\\nr3\\n'<CR>"), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(ed->bufmgr), 2);
    MAG_ASSERT(mag_editor_current_buf(ed)->scratch);
    MAG_ASSERT_STR_EQ(mag_buffer_display_name(mag_editor_current_buf(ed)),
                      "*shell*");
    text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "r1\nr2\nr3\n");
    free(text);

    mag_editor_destroy(ed);
}

int main(void) {
    MAG_RUN_TEST(pipe_large_payload_deadlock_free_and_early_sigpipe);
    MAG_RUN_TEST(pipe_multi_cursor_atomic_filter_and_error_rollback);
    MAG_RUN_TEST(pipe_insert_and_scratch_run);
    MAG_TEST_SUMMARY();
}
