#include "lua_api.h"
#include "pipe.h"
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

MAG_TEST(lua_keymap_which_key_commands_and_buffer_api) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);
    mag_pipe_attach(ed);

    mag_lua *ml = mag_lua_create(ed);
    MAG_ASSERT(ml != NULL);

    /* Register Lua keymap + custom :Greet command + manipulate buffer via Lua. */
    const char *script =
        "mag.group('n', '<Space>t', 'tools')\n"
        "mag.map('n', '<Space>th', function()\n"
        "  local b = mag.buf()\n"
        "  b:insert(0, 'hello from lua\\n')\n"
        "  mag.notify('inserted header')\n"
        "end, 'insert header')\n"
        "mag.cmd('Greet', function(arg)\n"
        "  local b = mag.buf()\n"
        "  b:insert(b:byte_len(), 'hi ' .. arg)\n"
        "end, 'append greeting')\n";

    MAG_ASSERT_EQ_INT(mag_lua_exec_string(ml, script, "test"), MAG_OK);

    /* User Lua keymap automatically appears in live which-key! */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "<Space>t"), MAG_OK);
    mag_which_key_entry wk[8];
    const char *title = NULL;
    size_t cnt = mag_editor_which_key(ed, wk, 8, &title);
    MAG_ASSERT_EQ_SIZE(cnt, 1);
    MAG_ASSERT_STR_EQ(title, "tools");
    MAG_ASSERT_STR_EQ(wk[0].label, "h");
    MAG_ASSERT_STR_EQ(wk[0].desc, "insert header");

    /* Pressing 'h' finishes <Space>th and executes the Lua closure. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "h"), MAG_OK);
    MAG_ASSERT_STR_EQ(ed->status_msg, "inserted header");

    /* Custom :Greet command works from ex command line. */
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, ":Greet magnes<CR>"), MAG_OK);
    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "hello from lua\nhi magnes");
    free(text);

    /* Buffer list & line API check. */
    const char *check_script =
        "local bufs = mag.buffers()\n"
        "assert(#bufs == 1)\n"
        "assert(bufs[1]:line(0) == 'hello from lua')\n"
        "assert(bufs[1]:line(1) == 'hi magnes')\n"
        "assert(bufs[1]:is_dirty())\n";
    MAG_ASSERT_EQ_INT(mag_lua_exec_string(ml, check_script, "check"), MAG_OK);

    /* Runtime Lua error surfaces cleanly in statusline without crashing. */
    MAG_ASSERT_EQ_INT(mag_lua_exec_string(ml, "error('kaboom')", "errtest"),
                      MAG_ERR_LUA);
    MAG_ASSERT(ed->status_is_error);
    MAG_ASSERT(strstr(ed->status_msg, "kaboom") != NULL);

    mag_lua_destroy(ml);
    mag_editor_destroy(ed);
}

MAG_TEST(lua_default_runtime_script_and_pipe_integration) {
    mag_editor *ed = mag_editor_create(80, 24);
    MAG_ASSERT(ed != NULL);
    mag_pipe_attach(ed);

    mag_lua *ml = mag_lua_create(ed);
    MAG_ASSERT(ml != NULL);

    /* Load runtime/default_init.lua directly. */
    MAG_ASSERT_EQ_INT(mag_lua_load_file(ml, "runtime/default_init.lua"),
                      MAG_OK);

    /* Insert unsorted lines, select all 3 with xxx, run <Space>ps (sort)! */
    MAG_ASSERT_EQ_INT(
        mag_editor_feed_keys(ed, "icherry<CR>apple<CR>banana<CR><Esc>gg"),
        MAG_OK);
    MAG_ASSERT_EQ_INT(mag_editor_feed_keys(ed, "xxx<Space>ps"), MAG_OK);

    char *text = copy_doc_str(ed);
    MAG_ASSERT_STR_EQ(text, "apple\nbanana\ncherry\n");
    free(text);

    /* :BufInfo command reports metrics in statusline. */
    MAG_ASSERT_EQ_INT(mag_editor_exec_command(ed, "BufInfo"), MAG_OK);
    MAG_ASSERT(!ed->status_is_error);
    MAG_ASSERT(strstr(ed->status_msg, "[+]") != NULL);

    /* :Scratch opens a new scratch buffer cleanly. */
    MAG_ASSERT_EQ_INT(mag_editor_exec_command(ed, "Scratch *notes*"), MAG_OK);
    MAG_ASSERT(mag_editor_current_buf(ed)->scratch);
    MAG_ASSERT_STR_EQ(mag_buffer_display_name(mag_editor_current_buf(ed)),
                      "*notes*");

    /* mag.open(path, line, col) jumps straight to target position. */
    char path[256];
    snprintf(path, sizeof(path), "/tmp/magnes_lua_open_%ld.txt",
             (long)getpid());
    FILE *fp = fopen(path, "wb");
    MAG_ASSERT(fp != NULL);
    fputs("one\ntwo target\nthree\n", fp);
    fclose(fp);

    char open_lua[320];
    snprintf(open_lua, sizeof(open_lua), "assert(mag.open('%s', 2, 5))", path);
    MAG_ASSERT_EQ_INT(mag_lua_exec_string(ml, open_lua, "open"), MAG_OK);

    mag_buffer *cur = mag_editor_current_buf(ed);
    ec_pos pos;
    MAG_ASSERT_EQ_INT(
        ec_doc_byte_to_pos(cur->doc, ec_sel_get(cur->sel, 0).head, &pos),
        EC_OK);
    MAG_ASSERT_EQ_SIZE(pos.line, 1);
    MAG_ASSERT_EQ_SIZE(pos.col, 4);

    mag_lua_destroy(ml);
    mag_editor_destroy(ed);
    (void)unlink(path);
}

int main(void) {
    MAG_RUN_TEST(lua_keymap_which_key_commands_and_buffer_api);
    MAG_RUN_TEST(lua_default_runtime_script_and_pipe_integration);
    MAG_TEST_SUMMARY();
}
