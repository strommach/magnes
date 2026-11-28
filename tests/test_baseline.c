#include "editcore.h"
#include "magnes.h"
#include "test_harness.h"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

MAG_TEST(version_strings) {
    MAG_ASSERT(mag_version_string() != NULL);
    MAG_ASSERT_STR_EQ(mag_version_string(), MAG_VERSION_STRING);
    MAG_ASSERT(mag_editcore_version_string() != NULL);
    MAG_ASSERT(strlen(mag_editcore_version_string()) > 0);
    MAG_ASSERT(mag_lua_version_string() != NULL);
    MAG_ASSERT(strlen(mag_lua_version_string()) > 0);
}

MAG_TEST(editcore_linkage_and_undo_redo) {
    ec_doc *doc = ec_doc_create(NULL);
    char buf[32];

    MAG_ASSERT(doc != NULL);
    MAG_ASSERT_EQ_INT(ec_doc_insert(doc, 0, "hello\nworld", 11), EC_OK);
    MAG_ASSERT_EQ_SIZE(ec_doc_byte_len(doc), 11);
    MAG_ASSERT_EQ_SIZE(ec_doc_line_count(doc), 2);
    MAG_ASSERT(ec_doc_debug_validate(doc));

    MAG_ASSERT_EQ_INT(ec_doc_undo(doc), EC_OK);
    MAG_ASSERT_EQ_SIZE(ec_doc_byte_len(doc), 0);

    MAG_ASSERT_EQ_INT(ec_doc_redo(doc), EC_OK);
    MAG_ASSERT_EQ_SIZE(ec_doc_copy(doc, 0, buf, sizeof(buf)), 11);
    MAG_ASSERT_MEM_EQ(buf, "hello\nworld", 11);

    ec_doc_destroy(doc);
}

MAG_TEST(luajit_linkage_and_eval) {
    lua_State *L = luaL_newstate();
    MAG_ASSERT(L != NULL);
    luaL_openlibs(L);

    MAG_ASSERT_EQ_INT(
        luaL_dostring(L, "local t = {'mag', 'nes'}; return table.concat(t)"),
        0);
    MAG_ASSERT(lua_isstring(L, -1));
    MAG_ASSERT_STR_EQ(lua_tostring(L, -1), "magnes");

    lua_close(L);
}

MAG_TEST(runtime_selftest) {
    MAG_ASSERT_EQ_INT(mag_runtime_selftest(), MAG_OK);
}

int main(void) {
    MAG_RUN_TEST(version_strings);
    MAG_RUN_TEST(editcore_linkage_and_undo_redo);
    MAG_RUN_TEST(luajit_linkage_and_eval);
    MAG_RUN_TEST(runtime_selftest);
    MAG_TEST_SUMMARY();
}
