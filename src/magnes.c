#include "magnes.h"

#include "editcore.h"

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

    return MAG_OK;
}
