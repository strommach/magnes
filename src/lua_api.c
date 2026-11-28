#include "lua_api.h"

#include "nav.h"
#include "pipe.h"

#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAG_LUA_BUF_MT "mag.Buffer"
#define MAG_LUA_HOST_KEY "mag._host"

typedef struct mag_lua_cmd_entry {
    char *name;
    char *desc;
    int fn_ref;
} mag_lua_cmd_entry;

struct mag_lua {
    lua_State *L;
    mag_editor *ed;
    mag_lua_cmd_entry *cmds;
    size_t cmd_count;
    size_t cmd_cap;
};

typedef struct mag_lua_buf_ud {
    uint64_t id;
} mag_lua_buf_ud;

static char *lua_strdup(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len + 1);
    return copy;
}

static mag_lua *get_host(lua_State *L) {
    lua_getfield(L, LUA_REGISTRYINDEX, MAG_LUA_HOST_KEY);
    mag_lua *ml = (mag_lua *)lua_touserdata(L, -1);
    lua_pop(L, 1);
    if (ml == NULL || ml->ed == NULL) {
        luaL_error(L, "mag host is not initialized");
    }
    return ml;
}

static bool parse_mode_str(const char *s, mag_mode *out_mode) {
    if (s == NULL) {
        return false;
    }
    if (strcmp(s, "n") == 0 || strcmp(s, "normal") == 0) {
        *out_mode = MAG_MODE_NORMAL;
        return true;
    }
    if (strcmp(s, "i") == 0 || strcmp(s, "insert") == 0) {
        *out_mode = MAG_MODE_INSERT;
        return true;
    }
    if (strcmp(s, "s") == 0 || strcmp(s, "v") == 0 ||
        strcmp(s, "select") == 0 || strcmp(s, "visual") == 0) {
        *out_mode = MAG_MODE_SELECT;
        return true;
    }
    if (strcmp(s, "c") == 0 || strcmp(s, "command") == 0) {
        *out_mode = MAG_MODE_COMMAND;
        return true;
    }
    return false;
}

/* --------------------------------------------------------------------------
 * mag.Buffer Userdata Methods
 * -------------------------------------------------------------------------- */

static mag_buffer *check_buf(lua_State *L, int idx) {
    mag_lua *ml = get_host(L);
    mag_lua_buf_ud *ud = (mag_lua_buf_ud *)luaL_checkudata(L, idx,
                                                           MAG_LUA_BUF_MT);
    mag_buffer *buf = mag_bufmgr_find_by_id(ml->ed->bufmgr, ud->id);
    if (buf == NULL) {
        luaL_error(L, "attempt to access closed buffer #%llu",
                   (unsigned long long)ud->id);
    }
    return buf;
}

static void push_buf_handle(lua_State *L, const mag_buffer *buf) {
    if (buf == NULL) {
        lua_pushnil(L);
        return;
    }
    mag_lua_buf_ud *ud =
        (mag_lua_buf_ud *)lua_newuserdata(L, sizeof(mag_lua_buf_ud));
    ud->id = buf->id;
    luaL_getmetatable(L, MAG_LUA_BUF_MT);
    lua_setmetatable(L, -2);
}

static int l_buf_id(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_pushinteger(L, (lua_Integer)b->id);
    return 1;
}

static int l_buf_path(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    if (b->path != NULL) {
        lua_pushstring(L, b->path);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

static int l_buf_name(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_pushstring(L, mag_buffer_display_name(b));
    return 1;
}

static int l_buf_is_dirty(lua_State *L) {
    lua_pushboolean(L, mag_buffer_is_dirty(check_buf(L, 1)) ? 1 : 0);
    return 1;
}

static int l_buf_is_scratch(lua_State *L) {
    lua_pushboolean(L, check_buf(L, 1)->scratch ? 1 : 0);
    return 1;
}

static int l_buf_is_mmap(lua_State *L) {
    lua_pushboolean(L, check_buf(L, 1)->mmap_backed ? 1 : 0);
    return 1;
}

static int l_buf_byte_len(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)ec_doc_byte_len(check_buf(L, 1)->doc));
    return 1;
}

static int l_buf_line_count(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)ec_doc_line_count(check_buf(L, 1)->doc));
    return 1;
}

static int l_buf_revision(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)ec_doc_revision(check_buf(L, 1)->doc));
    return 1;
}

static int l_buf_text(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    size_t total = ec_doc_byte_len(b->doc);
    size_t start = 0;
    size_t len = total;

    if (lua_gettop(L) >= 2 && !lua_isnil(L, 2)) {
        lua_Integer s = luaL_checkinteger(L, 2);
        start = s > 0 ? (size_t)s : 0;
        if (start > total) {
            start = total;
        }
        len = total - start;
    }
    if (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) {
        lua_Integer req = luaL_checkinteger(L, 3);
        size_t r = req > 0 ? (size_t)req : 0;
        if (r < len) {
            len = r;
        }
    }

    if (len == 0) {
        lua_pushliteral(L, "");
        return 1;
    }

    char *tmp = (char *)malloc(len);
    if (tmp == NULL) {
        return luaL_error(L, "out of memory");
    }
    size_t got = ec_doc_copy(b->doc, start, tmp, len);
    lua_pushlstring(L, tmp, got);
    free(tmp);
    return 1;
}

static int l_buf_line(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_Integer line_idx = luaL_checkinteger(L, 2);
    if (line_idx < 0) {
        return luaL_argerror(L, 2, "line index must be >= 0");
    }
    ec_range lr;
    if (ec_doc_line_range(b->doc, (size_t)line_idx, false, &lr) != EC_OK) {
        lua_pushnil(L);
        return 1;
    }
    size_t len = lr.end - lr.start;
    if (len == 0) {
        lua_pushliteral(L, "");
        return 1;
    }
    char *tmp = (char *)malloc(len);
    if (tmp == NULL) {
        return luaL_error(L, "out of memory");
    }
    size_t got = ec_doc_copy(b->doc, lr.start, tmp, len);
    lua_pushlstring(L, tmp, got);
    free(tmp);
    return 1;
}

static int l_buf_insert(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_Integer off = luaL_checkinteger(L, 2);
    size_t len = 0;
    const char *s = luaL_checklstring(L, 3, &len);
    if (off < 0) {
        return luaL_argerror(L, 2, "offset must be >= 0");
    }
    ec_status st = ec_doc_insert(b->doc, (size_t)off, s, len);
    if (st != EC_OK) {
        return luaL_error(L, "insert failed (status=%d)", (int)st);
    }
    return 0;
}

static int l_buf_delete(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_Integer off = luaL_checkinteger(L, 2);
    lua_Integer len = luaL_checkinteger(L, 3);
    if (off < 0 || len < 0) {
        return luaL_argerror(L, 2, "offset and len must be >= 0");
    }
    ec_status st = ec_doc_delete(b->doc, (size_t)off, (size_t)len);
    if (st != EC_OK) {
        return luaL_error(L, "delete failed (status=%d)", (int)st);
    }
    return 0;
}

static int l_buf_replace(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_Integer off = luaL_checkinteger(L, 2);
    lua_Integer del_len = luaL_checkinteger(L, 3);
    size_t ins_len = 0;
    const char *s = luaL_checklstring(L, 4, &ins_len);
    if (off < 0 || del_len < 0) {
        return luaL_argerror(L, 2, "offset and del_len must be >= 0");
    }
    ec_status st =
        ec_doc_replace(b->doc, (size_t)off, (size_t)del_len, s, ins_len);
    if (st != EC_OK) {
        return luaL_error(L, "replace failed (status=%d)", (int)st);
    }
    return 0;
}

static int l_buf_undo(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_pushboolean(L, ec_doc_undo(b->doc) == EC_OK ? 1 : 0);
    return 1;
}

static int l_buf_redo(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_pushboolean(L, ec_doc_redo(b->doc) == EC_OK ? 1 : 0);
    return 1;
}

static int l_buf_cursor(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    ec_cursor c = ec_sel_get(b->sel, ec_sel_primary_index(b->sel));
    ec_pos pos;
    if (ec_doc_byte_to_pos(b->doc, c.head, &pos) != EC_OK) {
        pos.line = 0;
        pos.col = 0;
    }
    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (lua_Integer)pos.line);
    lua_setfield(L, -2, "line");
    lua_pushinteger(L, (lua_Integer)pos.col);
    lua_setfield(L, -2, "col");
    lua_pushinteger(L, (lua_Integer)c.head);
    lua_setfield(L, -2, "byte");
    lua_pushinteger(L, (lua_Integer)c.anchor);
    lua_setfield(L, -2, "anchor");
    return 1;
}

static int l_buf_set_cursor(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_Integer head = luaL_checkinteger(L, 2);
    lua_Integer anchor = lua_gettop(L) >= 3 ? luaL_checkinteger(L, 3) : head;
    if (head < 0 || anchor < 0) {
        return luaL_argerror(L, 2, "cursor offsets must be >= 0");
    }
    size_t total = ec_doc_byte_len(b->doc);
    size_t h = (size_t)head <= total ? (size_t)head : total;
    size_t a = (size_t)anchor <= total ? (size_t)anchor : total;
    (void)ec_sel_set_single(b->sel, a, h);
    return 0;
}

static int l_buf_cursor_count(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_pushinteger(L, (lua_Integer)ec_sel_count(b->sel));
    return 1;
}

static int l_buf_save(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    mag_status st;
    if (lua_gettop(L) >= 2 && !lua_isnil(L, 2)) {
        const char *path = luaL_checkstring(L, 2);
        st = mag_buffer_save_as(b, path);
    } else {
        st = mag_buffer_save(b);
    }
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_buf_switch(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_buffer *b = check_buf(L, 1);
    mag_status st = mag_bufmgr_switch(ml->ed->bufmgr, b->id);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static const luaL_Reg mag_buf_methods[] = {
    {"id", l_buf_id},
    {"path", l_buf_path},
    {"name", l_buf_name},
    {"is_dirty", l_buf_is_dirty},
    {"is_scratch", l_buf_is_scratch},
    {"is_mmap", l_buf_is_mmap},
    {"byte_len", l_buf_byte_len},
    {"line_count", l_buf_line_count},
    {"revision", l_buf_revision},
    {"text", l_buf_text},
    {"line", l_buf_line},
    {"insert", l_buf_insert},
    {"delete", l_buf_delete},
    {"replace", l_buf_replace},
    {"undo", l_buf_undo},
    {"redo", l_buf_redo},
    {"cursor", l_buf_cursor},
    {"set_cursor", l_buf_set_cursor},
    {"cursor_count", l_buf_cursor_count},
    {"save", l_buf_save},
    {"switch", l_buf_switch},
    {NULL, NULL}};

/* --------------------------------------------------------------------------
 * Global `mag.*` Functions
 * -------------------------------------------------------------------------- */

static int l_mag_map(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *mode_s = luaL_checkstring(L, 1);
    const char *lhs = luaL_checkstring(L, 2);
    const char *desc = luaL_optstring(L, 4, "");

    mag_mode mode;
    if (!parse_mode_str(mode_s, &mode)) {
        return luaL_argerror(L, 1, "invalid mode (expected n/i/s/c)");
    }

    mag_status st;
    if (lua_isfunction(L, 3)) {
        lua_pushvalue(L, 3);
        int ref = luaL_ref(L, LUA_REGISTRYINDEX);
        st = mag_keymap_bind_lua(ml->ed->keymap, mode, lhs, ref, desc);
        if (st != MAG_OK) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
        }
    } else if (lua_isstring(L, 3)) {
        const char *cmd = lua_tostring(L, 3);
        if (cmd[0] == ':') {
            cmd++;
        }
        st = mag_keymap_bind_command(ml->ed->keymap, mode, lhs, cmd, desc);
    } else {
        return luaL_argerror(L, 3, "expected function or command string");
    }

    if (st != MAG_OK) {
        return luaL_error(L, "mag.map failed for '%s'", lhs);
    }
    return 0;
}

static int l_mag_group(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *mode_s = luaL_checkstring(L, 1);
    const char *prefix = luaL_checkstring(L, 2);
    const char *desc = luaL_checkstring(L, 3);

    mag_mode mode;
    if (!parse_mode_str(mode_s, &mode)) {
        return luaL_argerror(L, 1, "invalid mode");
    }
    if (mag_keymap_set_group_desc(ml->ed->keymap, mode, prefix, desc) !=
        MAG_OK) {
        return luaL_error(L, "mag.group failed for '%s'", prefix);
    }
    return 0;
}

static int l_mag_unmap(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *mode_s = luaL_checkstring(L, 1);
    const char *lhs = luaL_checkstring(L, 2);
    mag_mode mode;
    if (!parse_mode_str(mode_s, &mode)) {
        return luaL_argerror(L, 1, "invalid mode");
    }
    lua_pushboolean(L, mag_keymap_unbind(ml->ed->keymap, mode, lhs) == MAG_OK
                           ? 1
                           : 0);
    return 1;
}

static int l_mag_cmd(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const char *desc = luaL_optstring(L, 3, "");

    if (name[0] == ':') {
        name++;
    }
    if (name[0] == '\0') {
        return luaL_argerror(L, 1, "command name must not be empty");
    }

    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);

    /* Overwrite existing command with the same name if already registered. */
    for (size_t i = 0; i < ml->cmd_count; i++) {
        if (strcmp(ml->cmds[i].name, name) == 0) {
            luaL_unref(L, LUA_REGISTRYINDEX, ml->cmds[i].fn_ref);
            ml->cmds[i].fn_ref = ref;
            char *ndesc = lua_strdup(desc);
            if (ndesc != NULL) {
                free(ml->cmds[i].desc);
                ml->cmds[i].desc = ndesc;
            }
            return 0;
        }
    }

    if (ml->cmd_count == ml->cmd_cap) {
        size_t new_cap = ml->cmd_cap == 0 ? 8 : ml->cmd_cap * 2;
        mag_lua_cmd_entry *next = (mag_lua_cmd_entry *)realloc(
            ml->cmds, new_cap * sizeof(*next));
        if (next == NULL) {
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
            return luaL_error(L, "out of memory");
        }
        ml->cmds = next;
        ml->cmd_cap = new_cap;
    }

    char *cname = lua_strdup(name);
    char *cdesc = lua_strdup(desc);
    if (cname == NULL || cdesc == NULL) {
        free(cname);
        free(cdesc);
        luaL_unref(L, LUA_REGISTRYINDEX, ref);
        return luaL_error(L, "out of memory");
    }

    ml->cmds[ml->cmd_count].name = cname;
    ml->cmds[ml->cmd_count].desc = cdesc;
    ml->cmds[ml->cmd_count].fn_ref = ref;
    ml->cmd_count++;
    return 0;
}

static int l_mag_exec(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *cmdline = luaL_checkstring(L, 1);
    mag_status st = mag_editor_exec_command(ml->ed, cmdline);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_feed(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *keys = luaL_checkstring(L, 1);
    mag_status st = mag_editor_feed_keys(ml->ed, keys);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_pipe(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *cmd = luaL_checkstring(L, 1);
    mag_status st = mag_pipe_filter_selections(ml->ed, cmd);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_pipe_insert(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *cmd = luaL_checkstring(L, 1);
    mag_status st = mag_pipe_insert_output(ml->ed, cmd);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_pipe_run(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *cmd = luaL_checkstring(L, 1);
    mag_status st = mag_pipe_run_to_scratch(ml->ed, cmd);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_notify(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *msg = luaL_checkstring(L, 1);
    bool is_err = lua_toboolean(L, 2) != 0;
    mag_editor_set_status(ml->ed, is_err, "%s", msg);
    return 0;
}

static int l_mag_open(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *path = luaL_checkstring(L, 1);
    lua_Integer line = luaL_optinteger(L, 2, 0);
    lua_Integer col = luaL_optinteger(L, 3, 0);
    mag_status st = mag_nav_open_location(ml->ed, path,
                                          line > 0 ? (size_t)line : 0,
                                          col > 0 ? (size_t)col : 0);
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_buf(lua_State *L) {
    mag_lua *ml = get_host(L);
    push_buf_handle(L, mag_editor_current_buf(ml->ed));
    return 1;
}

static int l_mag_buffers(lua_State *L) {
    mag_lua *ml = get_host(L);
    size_t count = mag_bufmgr_count(ml->ed->bufmgr);
    lua_createtable(L, (int)count, 0);
    if (count == 0) {
        return 1;
    }
    mag_buffer **mru = (mag_buffer **)calloc(count, sizeof(*mru));
    if (mru == NULL) {
        return luaL_error(L, "out of memory");
    }
    size_t got = mag_bufmgr_list_mru(ml->ed->bufmgr, mru, count);
    for (size_t i = 0; i < got && i < count; i++) {
        push_buf_handle(L, mru[i]);
        lua_rawseti(L, -2, (int)(i + 1));
    }
    free(mru);
    return 1;
}

static int l_mag_new_scratch(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *name = luaL_optstring(L, 1, "*scratch*");
    mag_buffer *b = mag_bufmgr_new_empty(ml->ed->bufmgr, name, true);
    push_buf_handle(L, b);
    return 1;
}

static int l_mag_version(lua_State *L) {
    lua_pushstring(L, mag_version_string());
    return 1;
}

static const luaL_Reg mag_global_funcs[] = {
    {"map", l_mag_map},
    {"group", l_mag_group},
    {"unmap", l_mag_unmap},
    {"cmd", l_mag_cmd},
    {"exec", l_mag_exec},
    {"feed", l_mag_feed},
    {"pipe", l_mag_pipe},
    {"pipe_insert", l_mag_pipe_insert},
    {"pipe_run", l_mag_pipe_run},
    {"notify", l_mag_notify},
    {"open", l_mag_open},
    {"buf", l_mag_buf},
    {"buffers", l_mag_buffers},
    {"new_scratch", l_mag_new_scratch},
    {"version", l_mag_version},
    {NULL, NULL}};

/* --------------------------------------------------------------------------
 * Editor Callbacks (Lua keybindings & custom :commands)
 * -------------------------------------------------------------------------- */

static mag_status lua_keymap_callback(mag_editor *ed, int lua_ref, void *ctx) {
    mag_lua *ml = (mag_lua *)ctx;
    if (ml == NULL || ml->L == NULL || lua_ref == LUA_NOREF) {
        return MAG_ERR_LUA;
    }
    lua_rawgeti(ml->L, LUA_REGISTRYINDEX, lua_ref);
    if (lua_pcall(ml->L, 0, 0, 0) != 0) {
        const char *err = lua_tostring(ml->L, -1);
        mag_editor_set_status(ed, true, "lua: %s", err ? err : "error");
        lua_pop(ml->L, 1);
        return MAG_ERR_LUA;
    }
    return MAG_OK;
}

static bool lua_command_callback(mag_editor *ed, const char *name,
                                 const char *arg, void *ctx) {
    mag_lua *ml = (mag_lua *)ctx;
    if (ml == NULL || ml->L == NULL || name == NULL) {
        return false;
    }
    for (size_t i = 0; i < ml->cmd_count; i++) {
        if (strcmp(ml->cmds[i].name, name) == 0) {
            lua_rawgeti(ml->L, LUA_REGISTRYINDEX, ml->cmds[i].fn_ref);
            lua_pushstring(ml->L, arg ? arg : "");
            if (lua_pcall(ml->L, 1, 0, 0) != 0) {
                const char *err = lua_tostring(ml->L, -1);
                mag_editor_set_status(ed, true, "lua :%s: %s", name,
                                      err ? err : "error");
                lua_pop(ml->L, 1);
            }
            return true;
        }
    }
    return false;
}

/* --------------------------------------------------------------------------
 * Lifecycle & Config Loader
 * -------------------------------------------------------------------------- */

mag_lua *mag_lua_create(mag_editor *ed) {
    if (ed == NULL) {
        return NULL;
    }
    mag_lua *ml = (mag_lua *)calloc(1, sizeof(*ml));
    if (ml == NULL) {
        return NULL;
    }

    lua_State *L = luaL_newstate();
    if (L == NULL) {
        free(ml);
        return NULL;
    }
    luaL_openlibs(L);

    ml->L = L;
    ml->ed = ed;

    lua_pushlightuserdata(L, ml);
    lua_setfield(L, LUA_REGISTRYINDEX, MAG_LUA_HOST_KEY);

    /* Register mag.Buffer metatable. */
    luaL_newmetatable(L, MAG_LUA_BUF_MT);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
#if LUA_VERSION_NUM == 501
    luaL_register(L, NULL, mag_buf_methods);
#else
    luaL_setfuncs(L, mag_buf_methods, 0);
#endif
    lua_pop(L, 1);

    /* Register global `mag` table. */
    lua_newtable(L);
#if LUA_VERSION_NUM == 501
    luaL_register(L, NULL, mag_global_funcs);
#else
    luaL_setfuncs(L, mag_global_funcs, 0);
#endif
    lua_setglobal(L, "mag");

    ed->lua_handler = lua_keymap_callback;
    ed->lua_ctx = ml;
    ed->cmd_handler = lua_command_callback;
    ed->cmd_ctx = ml;
    return ml;
}

void mag_lua_destroy(mag_lua *ml) {
    if (ml == NULL) {
        return;
    }
    if (ml->ed != NULL) {
        if (ml->ed->lua_ctx == ml) {
            ml->ed->lua_handler = NULL;
            ml->ed->lua_ctx = NULL;
        }
        if (ml->ed->cmd_ctx == ml) {
            ml->ed->cmd_handler = NULL;
            ml->ed->cmd_ctx = NULL;
        }
    }
    for (size_t i = 0; i < ml->cmd_count; i++) {
        free(ml->cmds[i].name);
        free(ml->cmds[i].desc);
    }
    free(ml->cmds);
    if (ml->L != NULL) {
        lua_close(ml->L);
    }
    free(ml);
}

mag_status mag_lua_exec_string(mag_lua *ml, const char *code,
                               const char *chunk_name) {
    if (ml == NULL || ml->L == NULL || code == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    const char *name = chunk_name != NULL ? chunk_name : "=(mag)";
    if (luaL_loadbuffer(ml->L, code, strlen(code), name) != 0 ||
        lua_pcall(ml->L, 0, 0, 0) != 0) {
        const char *err = lua_tostring(ml->L, -1);
        mag_editor_set_status(ml->ed, true, "lua: %s", err ? err : "error");
        lua_pop(ml->L, 1);
        return MAG_ERR_LUA;
    }
    return MAG_OK;
}

mag_status mag_lua_load_file(mag_lua *ml, const char *path) {
    if (ml == NULL || ml->L == NULL || path == NULL || path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    if (access(path, R_OK) != 0) {
        return MAG_ERR_NOT_FOUND;
    }
    if (luaL_loadfile(ml->L, path) != 0 || lua_pcall(ml->L, 0, 0, 0) != 0) {
        const char *err = lua_tostring(ml->L, -1);
        mag_editor_set_status(ml->ed, true, "lua (%s): %s", path,
                              err ? err : "error");
        lua_pop(ml->L, 1);
        return MAG_ERR_LUA;
    }
    return MAG_OK;
}

mag_status mag_lua_load_default_configs(mag_lua *ml) {
    if (ml == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    /* 1. Optional runtime default script ($MAGNES_RUNTIME, ./runtime, or installed). */
    const char *rt_dir = getenv("MAGNES_RUNTIME");
    char path_buf[1024];
    if (rt_dir != NULL && rt_dir[0] != '\0') {
        snprintf(path_buf, sizeof(path_buf), "%s/default_init.lua", rt_dir);
        if (access(path_buf, R_OK) == 0) {
            (void)mag_lua_load_file(ml, path_buf);
        }
    } else if (access("runtime/default_init.lua", R_OK) == 0) {
        (void)mag_lua_load_file(ml, "runtime/default_init.lua");
    }
#ifdef MAG_RUNTIME_DIR
    else {
        snprintf(path_buf, sizeof(path_buf), "%s/default_init.lua",
                 MAG_RUNTIME_DIR);
        if (access(path_buf, R_OK) == 0) {
            (void)mag_lua_load_file(ml, path_buf);
        }
    }
#endif

    /* 2. User init.lua ($XDG_CONFIG_HOME/mag/init.lua or ~/.config/mag/init.lua). */
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg != NULL && xdg[0] != '\0') {
        snprintf(path_buf, sizeof(path_buf), "%s/mag/init.lua", xdg);
        if (access(path_buf, R_OK) == 0) {
            return mag_lua_load_file(ml, path_buf);
        }
    } else if (home != NULL && home[0] != '\0') {
        snprintf(path_buf, sizeof(path_buf), "%s/.config/mag/init.lua", home);
        if (access(path_buf, R_OK) == 0) {
            return mag_lua_load_file(ml, path_buf);
        }
    }

    return MAG_OK;
}
