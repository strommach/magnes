#include "lua_api.h"
#include "syntax.h"
#include "test_harness.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static bool has_mark_with_tag(const mag_buffer *buf, size_t byte_off,
                              mag_hl_tag expected_tag) {
    ec_extmark marks[32];
    ec_range r;
    r.start = byte_off;
    r.end = byte_off + 1;
    size_t n = ec_marks_query(buf->marks, r, MAG_MARK_NS_SYNTAX, true, marks,
                              32);
    for (size_t i = 0; i < n && i < 32; i++) {
        if (marks[i].tag == (uint32_t)expected_tag) {
            return true;
        }
    }
    return false;
}

MAG_TEST(detect_all_core_languages_and_custom_extensions) {
    mag_syntax *syn = mag_syntax_create();
    MAG_ASSERT(syn != NULL);

    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "src/main.c"), "c");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "app.cpp"), "cpp");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "Main.java"), "java");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "script.py"), "python");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "index.js"), "javascript");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "types.ts"), "typescript");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "game.odin"), "odin");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "server.go"), "go");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "lib.rs"), "rust");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "Program.cs"), "c_sharp");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "app.rb"), "ruby");
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "init.lua"), "lua");
    MAG_ASSERT(mag_syntax_detect_lang(syn, "notes.txt") == NULL);

    /* Custom extension registration works cleanly. */
    MAG_ASSERT_EQ_INT(mag_syntax_register_ext(syn, "glsl", "c"), MAG_OK);
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "shader.glsl"), "c");

    /* Tree-sitter capture-name mapping. */
    MAG_ASSERT_EQ_INT(mag_syntax_capture_to_hl("keyword.control"),
                      MAG_HL_KEYWORD);
    MAG_ASSERT_EQ_INT(mag_syntax_capture_to_hl("string.special"),
                      MAG_HL_STRING);
    MAG_ASSERT_EQ_INT(mag_syntax_capture_to_hl("comment.line"),
                      MAG_HL_COMMENT);
    MAG_ASSERT_EQ_INT(mag_syntax_capture_to_hl("function.call"),
                      MAG_HL_FUNCTION);
    MAG_ASSERT_EQ_INT(mag_syntax_capture_to_hl("type.builtin"), MAG_HL_TYPE);

    mag_syntax_destroy(syn);
}

MAG_TEST(highlight_c_odin_rust_python_lua_and_auto_refresh) {
    mag_editor *ed = mag_editor_create(80, 24);
    mag_syntax *syn = mag_syntax_create();
    MAG_ASSERT(ed != NULL && syn != NULL);
    mag_syntax_attach(ed, syn);

    /* 1. Odin file opened via bufmgr auto-highlights on BufOpen! */
    char odin_path[256];
    snprintf(odin_path, sizeof(odin_path), "/tmp/magnes_syn_%ld.odin",
             (long)getpid());
    FILE *fp = fopen(odin_path, "wb");
    MAG_ASSERT(fp != NULL);
    fputs("package main\n// greet\nmain :: proc() -> int {\n    return 42\n}\n",
          fp);
    fclose(fp);

    mag_buffer *obuf = NULL;
    MAG_ASSERT_EQ_INT(mag_bufmgr_open(ed->bufmgr, odin_path, &obuf), MAG_OK);
    MAG_ASSERT(obuf != NULL);
    MAG_ASSERT_STR_EQ(mag_syntax_buffer_lang(syn, obuf), "odin");
    MAG_ASSERT(mag_syntax_buffer_backend(syn, obuf) != MAG_SYNTAX_NONE);
    MAG_ASSERT(has_mark_with_tag(obuf, 0, MAG_HL_KEYWORD));  /* package */
    MAG_ASSERT(has_mark_with_tag(obuf, 14, MAG_HL_COMMENT)); /* // greet */
    MAG_ASSERT(has_mark_with_tag(obuf, 30, MAG_HL_KEYWORD)); /* proc */
    MAG_ASSERT(has_mark_with_tag(obuf, 40, MAG_HL_TYPE));    /* int */
    MAG_ASSERT(has_mark_with_tag(obuf, 57, MAG_HL_NUMBER));  /* 42 */
    (void)unlink(odin_path);

    /* 2. Python buffer + live incremental edit re-highlights automatically! */
    mag_buffer *py = mag_bufmgr_new_empty(ed->bufmgr, "demo.py", false);
    MAG_ASSERT(py != NULL);
    MAG_ASSERT_EQ_INT(
        ec_doc_insert(py->doc, 0, "def hi():\n    # note\n    return \"ok\"\n",
                      36),
        EC_OK);
    MAG_ASSERT(has_mark_with_tag(py, 0, MAG_HL_KEYWORD));  /* def */
    MAG_ASSERT(has_mark_with_tag(py, 4, MAG_HL_FUNCTION)); /* hi */
    MAG_ASSERT(has_mark_with_tag(py, 15, MAG_HL_COMMENT)); /* # note */
    MAG_ASSERT(has_mark_with_tag(py, 32, MAG_HL_STRING));  /* "ok" */

    /* 3. Lua API mag.syntax_info() and mag.syntax_register() integration. */
    mag_lua *ml = mag_lua_create(ed);
    MAG_ASSERT(ml != NULL);
    MAG_ASSERT_EQ_INT(
        mag_lua_exec_string(
            ml,
            "local info = mag.syntax_info()\n"
            "assert(info.lang == 'python')\n"
            "assert(info.backend == 'builtin' or info.backend == 'tree-sitter')\n"
            "assert(mag.syntax_register('.myrs', 'rust'))\n",
            "syn_lua"),
        MAG_OK);
    MAG_ASSERT_STR_EQ(mag_syntax_detect_lang(syn, "foo.myrs"), "rust");

    mag_lua_destroy(ml);
    mag_syntax_attach(ed, NULL);
    mag_syntax_destroy(syn);
    mag_editor_destroy(ed);
}

int main(void) {
    MAG_RUN_TEST(detect_all_core_languages_and_custom_extensions);
    MAG_RUN_TEST(highlight_c_odin_rust_python_lua_and_auto_refresh);
    MAG_TEST_SUMMARY();
}
