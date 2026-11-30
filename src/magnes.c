#include "magnes.h"

#include "editcore.h"
#include "iridium.h"
#include "rigel.h"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#ifdef MAG_HAS_LUAJIT
#include <luajit.h>
#endif
#include <stdio.h>
#include <string.h>

#define MAG_STR_HELPER(x) #x
#define MAG_STR(x) MAG_STR_HELPER(x)

static const char mag_ec_version[] =
    MAG_STR(EC_VERSION_MAJOR) "." MAG_STR(EC_VERSION_MINOR) "."
    MAG_STR(EC_VERSION_PATCH);

const char *mag_version_string(void) {
    return MAG_VERSION_STRING;
}

const char *mag_editcore_version_string(void) {
    return mag_ec_version;
}

const char *mag_rigel_version_string(void) {
    return rigel_version();
}

const char *mag_lua_version_string(void) {
#ifdef LUAJIT_VERSION
    return LUAJIT_VERSION;
#else
    return LUA_RELEASE;
#endif
}

mag_status mag_runtime_selftest(void) {
    ec_doc *doc = ec_doc_create(NULL);
    if (doc == NULL) {
        return MAG_ERR_NOMEM;
    }

    if (ec_doc_insert(doc, 0, "magnes\n", 7) != EC_OK ||
        ec_doc_byte_len(doc) != 7 || ec_doc_line_count(doc) != 2) {
        ec_doc_destroy(doc);
        return MAG_ERR_EDITCORE;
    }
    ec_doc_destroy(doc);

    lua_State *L = luaL_newstate();
    if (L == NULL) {
        return MAG_ERR_NOMEM;
    }
    luaL_openlibs(L);

    if (luaL_dostring(L, "return 40 + 2") != 0) {
        lua_close(L);
        return MAG_ERR_LUA;
    }

    lua_Integer result = lua_tointeger(L, -1);
    lua_close(L);

    if (result != 42) {
        return MAG_ERR_LUA;
    }

    if (ird_score("nav", 3, "src/nav.c", 9, IRD_SMART_CASE, NULL) ==
        IRD_SCORE_MIN) {
        return MAG_ERR_NOT_FOUND;
    }

    rigel_status_t rerr = RIGEL_OK;
    rigel_matcher_t *rm =
        rigel_compile_cstr("magnes_[0-9]+", RIGEL_FLAG_SMART_CASE, &rerr);
    if (rm == NULL || rerr != RIGEL_OK) {
        rigel_matcher_free(rm);
        return MAG_ERR_IO;
    }
    rigel_span_t rspan;
    bool rfound = rigel_find_first(rm, "hello magnes_42!", 16, &rspan);
    rigel_matcher_free(rm);
    if (!rfound || rspan.start != 6 || rspan.end != 15) {
        return MAG_ERR_NOT_FOUND;
    }

    return MAG_OK;
}
