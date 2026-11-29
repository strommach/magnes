#include "lua_api.h"

#include "nav.h"
#include "pipe.h"
#include "syntax.h"
#include "term.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAG_LUA_BUF_MT "mag.Buffer"
#define MAG_LUA_PROC_MT "mag.Proc"
#define MAG_LUA_HOST_KEY "mag._host"
#define MAG_LUA_MAX_JOBS 16u

typedef struct mag_lua_cmd_entry {
    char *name;
    char *desc;
    int fn_ref;
} mag_lua_cmd_entry;

typedef struct mag_lua_evt_entry {
    uint64_t id;
    mag_event_kind kind;
    int fn_ref;
} mag_lua_evt_entry;

typedef struct mag_lua_job {
    uint64_t id;
    bool active;
    pid_t pid;
    int in_fd;
    int out_fd;
    int err_fd;
    bool close_stdin_after_flush;
    mag_strbuf in_queue;
    size_t in_sent;
    int on_stdout_ref;
    int on_stderr_ref;
    int on_exit_ref;
    bool exited;
    int exit_code;
} mag_lua_job;

struct mag_lua {
    lua_State *L;
    mag_editor *ed;
    mag_lua_cmd_entry *cmds;
    size_t cmd_count;
    size_t cmd_cap;
    mag_lua_evt_entry *evts;
    size_t evt_count;
    size_t evt_cap;
    uint64_t next_evt_id;
    uint64_t next_job_id;
    mag_lua_job jobs[MAG_LUA_MAX_JOBS];
};

typedef struct mag_lua_buf_ud {
    uint64_t id;
} mag_lua_buf_ud;

typedef struct mag_lua_proc_ud {
    uint64_t id;
} mag_lua_proc_ud;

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

static bool parse_event_name(const char *s, mag_event_kind *out_kind) {
    if (s == NULL) {
        return false;
    }
    if (strcmp(s, "BufOpen") == 0) {
        *out_kind = MAG_EVT_BUF_OPEN;
        return true;
    }
    if (strcmp(s, "BufSave") == 0) {
        *out_kind = MAG_EVT_BUF_SAVE;
        return true;
    }
    if (strcmp(s, "BufChange") == 0) {
        *out_kind = MAG_EVT_BUF_CHANGE;
        return true;
    }
    if (strcmp(s, "ModeChange") == 0) {
        *out_kind = MAG_EVT_MODE_CHANGE;
        return true;
    }
    if (strcmp(s, "CursorMove") == 0) {
        *out_kind = MAG_EVT_CURSOR_MOVE;
        return true;
    }
    return false;
}

static const char *event_kind_name(mag_event_kind kind) {
    switch (kind) {
    case MAG_EVT_BUF_OPEN:
        return "BufOpen";
    case MAG_EVT_BUF_SAVE:
        return "BufSave";
    case MAG_EVT_BUF_CHANGE:
        return "BufChange";
    case MAG_EVT_MODE_CHANGE:
        return "ModeChange";
    case MAG_EVT_CURSOR_MOVE:
        return "CursorMove";
    }
    return "Unknown";
}

static uint32_t parse_mark_ns(lua_State *L, int idx) {
    if (lua_isnumber(L, idx)) {
        lua_Integer v = lua_tointeger(L, idx);
        return v >= 0 ? (uint32_t)v : 0u;
    }
    const char *s = luaL_checkstring(L, idx);
    if (strcmp(s, "search") == 0) {
        return MAG_MARK_NS_SEARCH;
    }
    if (strcmp(s, "visual") == 0) {
        return MAG_MARK_NS_VISUAL;
    }
    if (strcmp(s, "user") == 0) {
        return MAG_MARK_NS_USER;
    }
    if (strcmp(s, "syntax") == 0) {
        return MAG_MARK_NS_SYNTAX;
    }
    if (strcmp(s, "diag") == 0) {
        return MAG_MARK_NS_DIAG;
    }
    return (uint32_t)luaL_argerror(
        L, idx, "unknown namespace (expected syntax/diag/user/search/number)");
}

static uint32_t parse_hl_tag(lua_State *L, int idx) {
    if (lua_isnumber(L, idx)) {
        lua_Integer v = lua_tointeger(L, idx);
        return v >= 0 ? (uint32_t)v : 0u;
    }
    const char *s = luaL_checkstring(L, idx);
    if (strcmp(s, "none") == 0) {
        return MAG_HL_NONE;
    }
    if (strcmp(s, "keyword") == 0) {
        return MAG_HL_KEYWORD;
    }
    if (strcmp(s, "string") == 0) {
        return MAG_HL_STRING;
    }
    if (strcmp(s, "comment") == 0) {
        return MAG_HL_COMMENT;
    }
    if (strcmp(s, "number") == 0) {
        return MAG_HL_NUMBER;
    }
    if (strcmp(s, "type") == 0) {
        return MAG_HL_TYPE;
    }
    if (strcmp(s, "function") == 0) {
        return MAG_HL_FUNCTION;
    }
    if (strcmp(s, "operator") == 0) {
        return MAG_HL_OPERATOR;
    }
    if (strcmp(s, "diag_error") == 0 || strcmp(s, "error") == 0) {
        return MAG_HL_DIAG_ERROR;
    }
    if (strcmp(s, "diag_warn") == 0 || strcmp(s, "warn") == 0) {
        return MAG_HL_DIAG_WARN;
    }
    if (strcmp(s, "diag_info") == 0 || strcmp(s, "info") == 0) {
        return MAG_HL_DIAG_INFO;
    }
    if (strcmp(s, "diff_add") == 0) {
        return MAG_HL_DIFF_ADD;
    }
    if (strcmp(s, "diff_del") == 0) {
        return MAG_HL_DIFF_DEL;
    }
    return (uint32_t)luaL_argerror(L, idx, "unknown highlight tag");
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

static int l_buf_add_mark(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    uint32_t ns = parse_mark_ns(L, 2);
    lua_Integer start = luaL_checkinteger(L, 3);
    lua_Integer end = luaL_checkinteger(L, 4);
    uint32_t tag = parse_hl_tag(L, 5);
    lua_Integer udata = luaL_optinteger(L, 6, 0);
    if (start < 0 || end < start) {
        return luaL_argerror(L, 3, "invalid byte range [start, end)");
    }

    ec_extmark m;
    memset(&m, 0, sizeof(m));
    m.start = (size_t)start;
    m.end = (size_t)end;
    m.ns = ns;
    m.tag = tag;
    m.user_data = udata >= 0 ? (uint64_t)udata : 0u;
    m.start_gravity = EC_GRAVITY_LEFT;
    m.end_gravity = EC_GRAVITY_RIGHT;

    uint64_t id = 0;
    if (ec_marks_add(b->marks, m, &id) != EC_OK) {
        return luaL_error(L, "add_mark failed");
    }
    lua_pushinteger(L, (lua_Integer)id);
    return 1;
}

static int l_buf_remove_mark(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    lua_Integer id = luaL_checkinteger(L, 2);
    if (id <= 0) {
        lua_pushboolean(L, 0);
        return 1;
    }
    lua_pushboolean(L, ec_marks_remove(b->marks, (uint64_t)id) == EC_OK ? 1 : 0);
    return 1;
}

static int l_buf_clear_marks(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    uint32_t ns = parse_mark_ns(L, 2);
    ec_marks_clear_ns(b->marks, ns);
    return 0;
}

static int l_buf_marks(lua_State *L) {
    mag_buffer *b = check_buf(L, 1);
    size_t total = ec_doc_byte_len(b->doc);
    size_t start = 0;
    size_t end = total;
    bool filter_ns = false;
    uint32_t ns = 0;

    if (lua_gettop(L) >= 2 && !lua_isnil(L, 2)) {
        lua_Integer s = luaL_checkinteger(L, 2);
        start = s > 0 ? (size_t)s : 0;
    }
    if (lua_gettop(L) >= 3 && !lua_isnil(L, 3)) {
        lua_Integer e = luaL_checkinteger(L, 3);
        end = e > 0 ? (size_t)e : 0;
    }
    if (lua_gettop(L) >= 4 && !lua_isnil(L, 4)) {
        filter_ns = true;
        ns = parse_mark_ns(L, 4);
    }

    ec_range qr;
    qr.start = start;
    qr.end = end;
    size_t count = ec_marks_query(b->marks, qr, ns, filter_ns, NULL, 0);
    lua_createtable(L, (int)count, 0);
    if (count == 0) {
        return 1;
    }

    ec_extmark *buf = (ec_extmark *)calloc(count, sizeof(*buf));
    if (buf == NULL) {
        return luaL_error(L, "out of memory");
    }
    size_t got = ec_marks_query(b->marks, qr, ns, filter_ns, buf, count);
    for (size_t i = 0; i < got && i < count; i++) {
        lua_createtable(L, 0, 6);
        lua_pushinteger(L, (lua_Integer)buf[i].id);
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, (lua_Integer)buf[i].start);
        lua_setfield(L, -2, "start");
        lua_pushinteger(L, (lua_Integer)buf[i].end);
        lua_setfield(L, -2, "end");
        lua_pushinteger(L, (lua_Integer)buf[i].ns);
        lua_setfield(L, -2, "ns");
        lua_pushinteger(L, (lua_Integer)buf[i].tag);
        lua_setfield(L, -2, "tag");
        lua_pushinteger(L, (lua_Integer)buf[i].user_data);
        lua_setfield(L, -2, "user_data");
        lua_rawseti(L, -2, (int)(i + 1));
    }
    free(buf);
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
    {"add_mark", l_buf_add_mark},
    {"remove_mark", l_buf_remove_mark},
    {"clear_marks", l_buf_clear_marks},
    {"marks", l_buf_marks},
    {NULL, NULL}};

/* --------------------------------------------------------------------------
 * Async Subprocess Engine (mag.spawn + mag.Proc for LSP / background tools)
 * -------------------------------------------------------------------------- */

static void close_fd(int *fd) {
    if (*fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

static void set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

static mag_lua_job *find_job_by_id(mag_lua *ml, uint64_t id) {
    if (ml == NULL || id == 0) {
        return NULL;
    }
    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        if (ml->jobs[i].active && ml->jobs[i].id == id) {
            return &ml->jobs[i];
        }
    }
    return NULL;
}

static void job_release_refs(lua_State *L, mag_lua_job *job) {
    if (L == NULL) {
        return;
    }
    if (job->on_stdout_ref != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, job->on_stdout_ref);
        job->on_stdout_ref = LUA_NOREF;
    }
    if (job->on_stderr_ref != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, job->on_stderr_ref);
        job->on_stderr_ref = LUA_NOREF;
    }
    if (job->on_exit_ref != LUA_NOREF) {
        luaL_unref(L, LUA_REGISTRYINDEX, job->on_exit_ref);
        job->on_exit_ref = LUA_NOREF;
    }
}

static void job_cleanup(mag_lua *ml, mag_lua_job *job, bool kill_child) {
    if (!job->active) {
        return;
    }
    close_fd(&job->in_fd);
    close_fd(&job->out_fd);
    close_fd(&job->err_fd);
    if (kill_child && job->pid > 0 && !job->exited) {
        (void)kill(job->pid, SIGTERM);
        int wst = 0;
        (void)waitpid(job->pid, &wst, WNOHANG);
    }
    mag_strbuf_free(&job->in_queue);
    job_release_refs(ml->L, job);
    memset(job, 0, sizeof(*job));
    job->in_fd = -1;
    job->out_fd = -1;
    job->err_fd = -1;
    job->on_stdout_ref = LUA_NOREF;
    job->on_stderr_ref = LUA_NOREF;
    job->on_exit_ref = LUA_NOREF;
}

static void job_flush_stdin(mag_lua_job *job) {
    if (job->in_fd < 0) {
        return;
    }
    struct sigaction ign_sa;
    struct sigaction old_sa;
    memset(&ign_sa, 0, sizeof(ign_sa));
    ign_sa.sa_handler = SIG_IGN;
    sigemptyset(&ign_sa.sa_mask);
    bool sig_saved = (sigaction(SIGPIPE, &ign_sa, &old_sa) == 0);

    while (job->in_sent < job->in_queue.len) {
        ssize_t nw = write(job->in_fd, job->in_queue.data + job->in_sent,
                           job->in_queue.len - job->in_sent);
        if (nw > 0) {
            job->in_sent += (size_t)nw;
        } else if (nw < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            close_fd(&job->in_fd);
            break;
        }
    }

    if (sig_saved) {
        (void)sigaction(SIGPIPE, &old_sa, NULL);
    }

    if (job->in_sent >= job->in_queue.len) {
        mag_strbuf_clear(&job->in_queue);
        job->in_sent = 0;
        if (job->close_stdin_after_flush) {
            close_fd(&job->in_fd);
        }
    }
}

static int l_proc_write(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_lua_proc_ud *ud =
        (mag_lua_proc_ud *)luaL_checkudata(L, 1, MAG_LUA_PROC_MT);
    size_t len = 0;
    const char *data = luaL_checklstring(L, 2, &len);
    mag_lua_job *job = find_job_by_id(ml, ud->id);
    if (job == NULL || job->in_fd < 0) {
        lua_pushboolean(L, 0);
        return 1;
    }
    if (len > 0) {
        if (mag_strbuf_append(&job->in_queue, data, len) != MAG_OK) {
            return luaL_error(L, "out of memory");
        }
        job_flush_stdin(job);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_proc_close_stdin(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_lua_proc_ud *ud =
        (mag_lua_proc_ud *)luaL_checkudata(L, 1, MAG_LUA_PROC_MT);
    mag_lua_job *job = find_job_by_id(ml, ud->id);
    if (job != NULL) {
        job->close_stdin_after_flush = true;
        job_flush_stdin(job);
        if (job->in_sent >= job->in_queue.len) {
            close_fd(&job->in_fd);
        }
    }
    return 0;
}

static int l_proc_kill(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_lua_proc_ud *ud =
        (mag_lua_proc_ud *)luaL_checkudata(L, 1, MAG_LUA_PROC_MT);
    int sig = (int)luaL_optinteger(L, 2, SIGTERM);
    mag_lua_job *job = find_job_by_id(ml, ud->id);
    if (job != NULL && job->pid > 0 && !job->exited) {
        (void)kill(job->pid, sig);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

static int l_proc_is_running(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_lua_proc_ud *ud =
        (mag_lua_proc_ud *)luaL_checkudata(L, 1, MAG_LUA_PROC_MT);
    mag_lua_job *job = find_job_by_id(ml, ud->id);
    lua_pushboolean(L, (job != NULL && job->active && !job->exited) ? 1 : 0);
    return 1;
}

static int l_proc_pid(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_lua_proc_ud *ud =
        (mag_lua_proc_ud *)luaL_checkudata(L, 1, MAG_LUA_PROC_MT);
    mag_lua_job *job = find_job_by_id(ml, ud->id);
    lua_pushinteger(L, job != NULL ? (lua_Integer)job->pid : 0);
    return 1;
}

static const luaL_Reg mag_proc_methods[] = {
    {"write", l_proc_write},
    {"close_stdin", l_proc_close_stdin},
    {"kill", l_proc_kill},
    {"is_running", l_proc_is_running},
    {"pid", l_proc_pid},
    {NULL, NULL}};

static int l_mag_spawn(lua_State *L) {
    mag_lua *ml = get_host(L);

    mag_lua_job *slot = NULL;
    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        if (!ml->jobs[i].active) {
            slot = &ml->jobs[i];
            break;
        }
    }
    if (slot == NULL) {
        return luaL_error(L, "too many active async jobs (max %u)",
                          (unsigned)MAG_LUA_MAX_JOBS);
    }

    char **argv = NULL;
    size_t argc = 0;
    const char *shell_cmd = NULL;

    if (lua_isstring(L, 1)) {
        shell_cmd = lua_tostring(L, 1);
    } else if (lua_istable(L, 1)) {
        argc = lua_objlen(L, 1);
        if (argc == 0) {
            return luaL_argerror(L, 1, "argv table must not be empty");
        }
        argv = (char **)calloc(argc + 1, sizeof(*argv));
        if (argv == NULL) {
            return luaL_error(L, "out of memory");
        }
        for (size_t i = 0; i < argc; i++) {
            lua_rawgeti(L, 1, (int)(i + 1));
            const char *s = lua_tostring(L, -1);
            if (s == NULL) {
                for (size_t j = 0; j < i; j++) {
                    free(argv[j]);
                }
                free(argv);
                return luaL_argerror(L, 1, "argv entries must be strings");
            }
            argv[i] = lua_strdup(s);
            lua_pop(L, 1);
        }
    } else {
        return luaL_argerror(L, 1, "expected command string or argv table");
    }

    int on_stdout_ref = LUA_NOREF;
    int on_stderr_ref = LUA_NOREF;
    int on_exit_ref = LUA_NOREF;

    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "on_stdout");
        if (lua_isfunction(L, -1)) {
            on_stdout_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
        lua_getfield(L, 2, "on_stderr");
        if (lua_isfunction(L, -1)) {
            on_stderr_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
        lua_getfield(L, 2, "on_exit");
        if (lua_isfunction(L, -1)) {
            on_exit_ref = luaL_ref(L, LUA_REGISTRYINDEX);
        } else {
            lua_pop(L, 1);
        }
    }

    int in_p[2] = {-1, -1};
    int out_p[2] = {-1, -1};
    int err_p[2] = {-1, -1};
    if (pipe(in_p) != 0 || pipe(out_p) != 0 || pipe(err_p) != 0) {
        close_fd(&in_p[0]);
        close_fd(&in_p[1]);
        close_fd(&out_p[0]);
        close_fd(&out_p[1]);
        close_fd(&err_p[0]);
        close_fd(&err_p[1]);
        for (size_t i = 0; i < argc; i++) {
            free(argv[i]);
        }
        free(argv);
        if (on_stdout_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, on_stdout_ref);
        }
        if (on_stderr_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, on_stderr_ref);
        }
        if (on_exit_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, on_exit_ref);
        }
        return luaL_error(L, "pipe() failed");
    }

    pid_t pid = fork();
    if (pid < 0) {
        close_fd(&in_p[0]);
        close_fd(&in_p[1]);
        close_fd(&out_p[0]);
        close_fd(&out_p[1]);
        close_fd(&err_p[0]);
        close_fd(&err_p[1]);
        for (size_t i = 0; i < argc; i++) {
            free(argv[i]);
        }
        free(argv);
        if (on_stdout_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, on_stdout_ref);
        }
        if (on_stderr_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, on_stderr_ref);
        }
        if (on_exit_ref != LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, on_exit_ref);
        }
        return luaL_error(L, "fork() failed");
    }

    if (pid == 0) {
        struct sigaction dfl_sa;
        memset(&dfl_sa, 0, sizeof(dfl_sa));
        dfl_sa.sa_handler = SIG_DFL;
        sigemptyset(&dfl_sa.sa_mask);
        (void)sigaction(SIGPIPE, &dfl_sa, NULL);

        (void)dup2(in_p[0], STDIN_FILENO);
        (void)dup2(out_p[1], STDOUT_FILENO);
        (void)dup2(err_p[1], STDERR_FILENO);

        close_fd(&in_p[0]);
        close_fd(&in_p[1]);
        close_fd(&out_p[0]);
        close_fd(&out_p[1]);
        close_fd(&err_p[0]);
        close_fd(&err_p[1]);

        if (argv != NULL) {
            (void)execvp(argv[0], argv);
        } else {
            char *const sh_argv[] = {"sh", "-c", (char *)(uintptr_t)shell_cmd,
                                     NULL};
            (void)execvp("/bin/sh", sh_argv);
        }
        _exit(127);
    }

    for (size_t i = 0; i < argc; i++) {
        free(argv[i]);
    }
    free(argv);

    close_fd(&in_p[0]);
    close_fd(&out_p[1]);
    close_fd(&err_p[1]);
    set_nonblock(in_p[1]);
    set_nonblock(out_p[0]);
    set_nonblock(err_p[0]);

    slot->id = ++ml->next_job_id;
    slot->active = true;
    slot->pid = pid;
    slot->in_fd = in_p[1];
    slot->out_fd = out_p[0];
    slot->err_fd = err_p[0];
    slot->close_stdin_after_flush = false;
    mag_strbuf_init(&slot->in_queue);
    slot->in_sent = 0;
    slot->on_stdout_ref = on_stdout_ref;
    slot->on_stderr_ref = on_stderr_ref;
    slot->on_exit_ref = on_exit_ref;
    slot->exited = false;
    slot->exit_code = -1;

    mag_lua_proc_ud *ud =
        (mag_lua_proc_ud *)lua_newuserdata(L, sizeof(mag_lua_proc_ud));
    ud->id = slot->id;
    luaL_getmetatable(L, MAG_LUA_PROC_MT);
    lua_setmetatable(L, -2);
    return 1;
}

static void invoke_str_cb(mag_lua *ml, int fn_ref, const char *data,
                          size_t len) {
    if (fn_ref == LUA_NOREF || ml->L == NULL) {
        return;
    }
    lua_rawgeti(ml->L, LUA_REGISTRYINDEX, fn_ref);
    lua_pushlstring(ml->L, data, len);
    if (lua_pcall(ml->L, 1, 0, 0) != 0) {
        const char *err = lua_tostring(ml->L, -1);
        mag_editor_set_status(ml->ed, true, "lua job: %s",
                              err ? err : "error");
        lua_pop(ml->L, 1);
    }
}

static void invoke_exit_cb(mag_lua *ml, int fn_ref, int code) {
    if (fn_ref == LUA_NOREF || ml->L == NULL) {
        return;
    }
    lua_rawgeti(ml->L, LUA_REGISTRYINDEX, fn_ref);
    lua_pushinteger(ml->L, (lua_Integer)code);
    if (lua_pcall(ml->L, 1, 0, 0) != 0) {
        const char *err = lua_tostring(ml->L, -1);
        mag_editor_set_status(ml->ed, true, "lua job exit: %s",
                              err ? err : "error");
        lua_pop(ml->L, 1);
    }
}

size_t mag_lua_active_jobs(const mag_lua *ml) {
    if (ml == NULL) {
        return 0;
    }
    size_t cnt = 0;
    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        if (ml->jobs[i].active) {
            cnt++;
        }
    }
    return cnt;
}

bool mag_lua_poll_jobs(mag_lua *ml, int timeout_ms) {
    if (ml == NULL) {
        return false;
    }

    struct pollfd pfds[MAG_LUA_MAX_JOBS * 3];
    size_t job_map[MAG_LUA_MAX_JOBS * 3];
    int fd_kind[MAG_LUA_MAX_JOBS * 3]; /* 0=in, 1=out, 2=err */
    nfds_t nfds = 0;

    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        mag_lua_job *j = &ml->jobs[i];
        if (!j->active) {
            continue;
        }
        if (j->in_fd >= 0 && j->in_sent < j->in_queue.len) {
            pfds[nfds].fd = j->in_fd;
            pfds[nfds].events = POLLOUT;
            pfds[nfds].revents = 0;
            job_map[nfds] = i;
            fd_kind[nfds] = 0;
            nfds++;
        }
        if (j->out_fd >= 0) {
            pfds[nfds].fd = j->out_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            job_map[nfds] = i;
            fd_kind[nfds] = 1;
            nfds++;
        }
        if (j->err_fd >= 0) {
            pfds[nfds].fd = j->err_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            job_map[nfds] = i;
            fd_kind[nfds] = 2;
            nfds++;
        }
    }

    bool any_activity = false;
    if (nfds > 0) {
        int rc = poll(pfds, nfds, timeout_ms);
        if (rc > 0) {
            char chunk[8192];
            for (nfds_t k = 0; k < nfds; k++) {
                if (pfds[k].revents == 0) {
                    continue;
                }
                mag_lua_job *j = &ml->jobs[job_map[k]];
                if (!j->active) {
                    continue;
                }
                if (fd_kind[k] == 0) {
                    job_flush_stdin(j);
                } else {
                    int *fdp = (fd_kind[k] == 1) ? &j->out_fd : &j->err_fd;
                    int cb_ref =
                        (fd_kind[k] == 1) ? j->on_stdout_ref : j->on_stderr_ref;
                    while (*fdp >= 0) {
                        ssize_t nr = read(*fdp, chunk, sizeof(chunk));
                        if (nr > 0) {
                            any_activity = true;
                            invoke_str_cb(ml, cb_ref, chunk, (size_t)nr);
                        } else if (nr == 0) {
                            close_fd(fdp);
                            break;
                        } else {
                            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                                break;
                            }
                            if (errno == EINTR) {
                                continue;
                            }
                            close_fd(fdp);
                            break;
                        }
                    }
                }
            }
        }
    }

    /* Reap exited children once stdout/stderr pipes have drained. */
    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        mag_lua_job *j = &ml->jobs[i];
        if (!j->active) {
            continue;
        }
        if (!j->exited && j->pid > 0) {
            int wst = 0;
            pid_t w = waitpid(j->pid, &wst, WNOHANG);
            if (w == j->pid) {
                j->exited = true;
                if (WIFEXITED(wst)) {
                    j->exit_code = WEXITSTATUS(wst);
                } else if (WIFSIGNALED(wst)) {
                    j->exit_code = 128 + WTERMSIG(wst);
                } else {
                    j->exit_code = 1;
                }
            }
        }
        if (j->exited && j->out_fd < 0 && j->err_fd < 0) {
            int exit_ref = j->on_exit_ref;
            int code = j->exit_code;
            j->on_exit_ref = LUA_NOREF;
            job_cleanup(ml, j, false);
            any_activity = true;
            if (exit_ref != LUA_NOREF) {
                invoke_exit_cb(ml, exit_ref, code);
                luaL_unref(ml->L, LUA_REGISTRYINDEX, exit_ref);
            }
        }
    }

    return any_activity;
}

static int l_mag_poll(lua_State *L) {
    mag_lua *ml = get_host(L);
    int timeout_ms = (int)luaL_optinteger(L, 1, 0);
    lua_pushboolean(L, mag_lua_poll_jobs(ml, timeout_ms) ? 1 : 0);
    return 1;
}

/* --------------------------------------------------------------------------
 * Global `mag.*` Functions (keymaps, commands, events, popups, plugins)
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

static int l_mag_on(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *evt_name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);

    mag_event_kind kind;
    if (!parse_event_name(evt_name, &kind)) {
        return luaL_argerror(
            L, 1,
            "unknown event (expected BufOpen/BufSave/BufChange/ModeChange/CursorMove)");
    }

    if (ml->evt_count == ml->evt_cap) {
        size_t new_cap = ml->evt_cap == 0 ? 8 : ml->evt_cap * 2;
        mag_lua_evt_entry *next = (mag_lua_evt_entry *)realloc(
            ml->evts, new_cap * sizeof(*next));
        if (next == NULL) {
            return luaL_error(L, "out of memory");
        }
        ml->evts = next;
        ml->evt_cap = new_cap;
    }

    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    uint64_t id = ++ml->next_evt_id;
    ml->evts[ml->evt_count].id = id;
    ml->evts[ml->evt_count].kind = kind;
    ml->evts[ml->evt_count].fn_ref = ref;
    ml->evt_count++;

    lua_pushinteger(L, (lua_Integer)id);
    return 1;
}

static int l_mag_off(lua_State *L) {
    mag_lua *ml = get_host(L);
    lua_Integer id = luaL_checkinteger(L, 1);
    for (size_t i = 0; i < ml->evt_count; i++) {
        if ((lua_Integer)ml->evts[i].id == id) {
            luaL_unref(L, LUA_REGISTRYINDEX, ml->evts[i].fn_ref);
            for (size_t j = i + 1; j < ml->evt_count; j++) {
                ml->evts[j - 1] = ml->evts[j];
            }
            ml->evt_count--;
            lua_pushboolean(L, 1);
            return 1;
        }
    }
    lua_pushboolean(L, 0);
    return 1;
}

static int l_mag_popup(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *title = luaL_checkstring(L, 1);

    if (lua_istable(L, 2)) {
        size_t n = lua_objlen(L, 2);
        const char **lines =
            n > 0 ? (const char **)calloc(n, sizeof(*lines)) : NULL;
        for (size_t i = 0; i < n; i++) {
            lua_rawgeti(L, 2, (int)(i + 1));
            lines[i] = lua_tostring(L, -1);
            if (lines[i] == NULL) {
                lines[i] = "";
            }
            lua_pop(L, 1);
        }
        (void)mag_editor_show_popup(ml->ed, title, lines, n);
        free(lines);
        return 0;
    }

    if (lua_isstring(L, 2)) {
        const char *text = lua_tostring(L, 2);
        char *copy = lua_strdup(text);
        if (copy == NULL) {
            return luaL_error(L, "out of memory");
        }
        size_t cap = 16;
        size_t n = 0;
        const char **lines = (const char **)calloc(cap, sizeof(*lines));
        if (lines == NULL) {
            free(copy);
            return luaL_error(L, "out of memory");
        }
        char *p = copy;
        for (;;) {
            if (n == cap) {
                size_t next_cap = cap * 2;
                const char **next = (const char **)realloc(
                    lines, next_cap * sizeof(*next));
                if (next == NULL) {
                    break;
                }
                lines = next;
                cap = next_cap;
            }
            lines[n++] = p;
            char *nl = strchr(p, '\n');
            if (nl == NULL) {
                break;
            }
            *nl = '\0';
            p = nl + 1;
        }
        (void)mag_editor_show_popup(ml->ed, title, lines, n);
        free(lines);
        free(copy);
        return 0;
    }

    return luaL_argerror(L, 2, "expected string or table of lines");
}

static int l_mag_popup_close(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_editor_close_popup(ml->ed);
    return 0;
}

static int l_mag_load_plugins(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *dir = luaL_checkstring(L, 1);
    lua_pushboolean(L, mag_lua_load_plugins_dir(ml, dir) == MAG_OK ? 1 : 0);
    return 1;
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

static int l_mag_syntax_register(lua_State *L) {
    mag_lua *ml = get_host(L);
    const char *ext = luaL_checkstring(L, 1);
    const char *lang = luaL_checkstring(L, 2);
    mag_syntax *syn = (mag_syntax *)ml->ed->syntax_ctx;
    if (syn == NULL) {
        lua_pushboolean(L, 0);
        return 1;
    }
    mag_status st = mag_syntax_register_ext(syn, ext, lang);
    if (st == MAG_OK) {
        mag_buffer *cur = mag_editor_current_buf(ml->ed);
        if (cur != NULL) {
            (void)mag_syntax_highlight_buffer(syn, cur);
        }
    }
    lua_pushboolean(L, st == MAG_OK ? 1 : 0);
    return 1;
}

static int l_mag_syntax_info(lua_State *L) {
    mag_lua *ml = get_host(L);
    mag_syntax *syn = (mag_syntax *)ml->ed->syntax_ctx;
    mag_buffer *cur = mag_editor_current_buf(ml->ed);
    lua_createtable(L, 0, 3);
    const char *lang =
        (syn != NULL && cur != NULL) ? mag_syntax_buffer_lang(syn, cur) : NULL;
    mag_syntax_backend bk = (syn != NULL && cur != NULL)
                                ? mag_syntax_buffer_backend(syn, cur)
                                : MAG_SYNTAX_NONE;
    if (lang != NULL) {
        lua_pushstring(L, lang);
    } else {
        lua_pushnil(L);
    }
    lua_setfield(L, -2, "lang");
    lua_pushstring(L, mag_syntax_backend_name(bk));
    lua_setfield(L, -2, "backend");
    lua_pushboolean(L, (syn != NULL && mag_syntax_has_treesitter(syn)) ? 1 : 0);
    lua_setfield(L, -2, "treesitter_loaded");
    return 1;
}

static const luaL_Reg mag_global_funcs[] = {
    {"map", l_mag_map},
    {"group", l_mag_group},
    {"unmap", l_mag_unmap},
    {"cmd", l_mag_cmd},
    {"on", l_mag_on},
    {"off", l_mag_off},
    {"popup", l_mag_popup},
    {"popup_close", l_mag_popup_close},
    {"spawn", l_mag_spawn},
    {"poll", l_mag_poll},
    {"load_plugins", l_mag_load_plugins},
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
    {"syntax_register", l_mag_syntax_register},
    {"syntax_info", l_mag_syntax_info},
    {"version", l_mag_version},
    {NULL, NULL}};

/* --------------------------------------------------------------------------
 * Editor Callbacks (Lua keybindings, custom :commands, lifecycle events)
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

static void lua_event_callback(mag_editor *ed, mag_event_kind kind,
                               uint64_t buf_id, const ec_edit_delta *delta,
                               mag_mode prev_mode, void *ctx) {
    mag_lua *ml = (mag_lua *)ctx;
    if (ml == NULL || ml->L == NULL || ml->evt_count == 0) {
        return;
    }

    /* Snapshot matching refs so listeners can safely call mag.on/off. */
    size_t cap = ml->evt_count;
    int *refs = (int *)calloc(cap, sizeof(*refs));
    if (refs == NULL) {
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < ml->evt_count; i++) {
        if (ml->evts[i].kind == kind) {
            refs[n++] = ml->evts[i].fn_ref;
        }
    }

    mag_buffer *buf =
        buf_id != 0 ? mag_bufmgr_find_by_id(ed->bufmgr, buf_id)
                    : mag_editor_current_buf(ed);

    for (size_t i = 0; i < n; i++) {
        lua_rawgeti(ml->L, LUA_REGISTRYINDEX, refs[i]);
        lua_createtable(ml->L, 0, 5);
        lua_pushstring(ml->L, event_kind_name(kind));
        lua_setfield(ml->L, -2, "event");

        push_buf_handle(ml->L, buf);
        lua_setfield(ml->L, -2, "buf");

        if (kind == MAG_EVT_BUF_CHANGE && delta != NULL) {
            lua_createtable(ml->L, 0, 10);
            lua_pushinteger(ml->L, (lua_Integer)delta->start_byte);
            lua_setfield(ml->L, -2, "start_byte");
            lua_pushinteger(ml->L, (lua_Integer)delta->old_end_byte);
            lua_setfield(ml->L, -2, "old_end_byte");
            lua_pushinteger(ml->L, (lua_Integer)delta->new_end_byte);
            lua_setfield(ml->L, -2, "new_end_byte");
            lua_pushinteger(ml->L, (lua_Integer)delta->start_pos.line);
            lua_setfield(ml->L, -2, "start_line");
            lua_pushinteger(ml->L, (lua_Integer)delta->start_pos.col);
            lua_setfield(ml->L, -2, "start_col");
            lua_pushinteger(ml->L, (lua_Integer)delta->old_end_pos.line);
            lua_setfield(ml->L, -2, "old_end_line");
            lua_pushinteger(ml->L, (lua_Integer)delta->old_end_pos.col);
            lua_setfield(ml->L, -2, "old_end_col");
            lua_pushinteger(ml->L, (lua_Integer)delta->new_end_pos.line);
            lua_setfield(ml->L, -2, "new_end_line");
            lua_pushinteger(ml->L, (lua_Integer)delta->new_end_pos.col);
            lua_setfield(ml->L, -2, "new_end_col");
            lua_pushinteger(ml->L, (lua_Integer)delta->revision);
            lua_setfield(ml->L, -2, "revision");
            lua_setfield(ml->L, -2, "delta");
        } else if (kind == MAG_EVT_MODE_CHANGE) {
            lua_pushstring(ml->L, mag_mode_name(prev_mode));
            lua_setfield(ml->L, -2, "old_mode");
            lua_pushstring(ml->L, mag_mode_name(ed->mode));
            lua_setfield(ml->L, -2, "mode");
        } else if (kind == MAG_EVT_CURSOR_MOVE && buf != NULL) {
            ec_cursor c = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
            ec_pos pos;
            if (ec_doc_byte_to_pos(buf->doc, c.head, &pos) != EC_OK) {
                pos.line = 0;
                pos.col = 0;
            }
            lua_createtable(ml->L, 0, 4);
            lua_pushinteger(ml->L, (lua_Integer)pos.line);
            lua_setfield(ml->L, -2, "line");
            lua_pushinteger(ml->L, (lua_Integer)pos.col);
            lua_setfield(ml->L, -2, "col");
            lua_pushinteger(ml->L, (lua_Integer)c.head);
            lua_setfield(ml->L, -2, "byte");
            lua_pushinteger(ml->L, (lua_Integer)c.anchor);
            lua_setfield(ml->L, -2, "anchor");
            lua_setfield(ml->L, -2, "cursor");
        }

        if (lua_pcall(ml->L, 1, 0, 0) != 0) {
            const char *err = lua_tostring(ml->L, -1);
            mag_editor_set_status(ed, true, "lua %s: %s",
                                  event_kind_name(kind), err ? err : "error");
            lua_pop(ml->L, 1);
        }
    }

    free(refs);
}

/* --------------------------------------------------------------------------
 * Lifecycle, Plugin Path & Autoloader
 * -------------------------------------------------------------------------- */

static void append_package_path(lua_State *L, const char *dir) {
    if (dir == NULL || dir[0] == '\0') {
        return;
    }
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        return;
    }
    lua_getfield(L, -1, "path");
    const char *cur = lua_tostring(L, -1);
    mag_strbuf sb;
    mag_strbuf_init(&sb);
    (void)mag_strbuf_append_fmt(&sb, "%s/?.lua;%s/?/init.lua", dir, dir);
    if (cur != NULL && cur[0] != '\0') {
        (void)mag_strbuf_append_fmt(&sb, ";%s", cur);
    }
    lua_pop(L, 1);
    if (sb.data != NULL) {
        lua_pushlstring(L, sb.data, sb.len);
        lua_setfield(L, -2, "path");
    }
    mag_strbuf_free(&sb);
    lua_pop(L, 1);
}

static int str_ptr_cmp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

mag_status mag_lua_load_plugins_dir(mag_lua *ml, const char *dir_path) {
    if (ml == NULL || dir_path == NULL || dir_path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    DIR *dp = opendir(dir_path);
    if (dp == NULL) {
        return MAG_ERR_NOT_FOUND;
    }

    append_package_path(ml->L, dir_path);

    char **files = NULL;
    size_t count = 0;
    size_t cap = 0;

    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        const char *name = ent->d_name;
        size_t nlen = strlen(name);
        if (nlen <= 4 || strcmp(name + nlen - 4, ".lua") != 0) {
            continue;
        }
        if (count == cap) {
            size_t next_cap = cap == 0 ? 8 : cap * 2;
            char **next = (char **)realloc(files, next_cap * sizeof(*next));
            if (next == NULL) {
                break;
            }
            files = next;
            cap = next_cap;
        }
        files[count++] = lua_strdup(name);
    }
    closedir(dp);

    if (count > 1) {
        qsort(files, count, sizeof(*files), str_ptr_cmp);
    }

    mag_status overall = MAG_OK;
    char full[1024];
    for (size_t i = 0; i < count; i++) {
        if (files[i] != NULL) {
            snprintf(full, sizeof(full), "%s/%s", dir_path, files[i]);
            if (mag_lua_load_file(ml, full) != MAG_OK) {
                overall = MAG_ERR_LUA;
            }
            free(files[i]);
        }
    }
    free(files);
    return overall;
}

mag_lua *mag_lua_create(mag_editor *ed) {
    if (ed == NULL) {
        return NULL;
    }
    mag_lua *ml = (mag_lua *)calloc(1, sizeof(*ml));
    if (ml == NULL) {
        return NULL;
    }

    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        ml->jobs[i].in_fd = -1;
        ml->jobs[i].out_fd = -1;
        ml->jobs[i].err_fd = -1;
        ml->jobs[i].on_stdout_ref = LUA_NOREF;
        ml->jobs[i].on_stderr_ref = LUA_NOREF;
        ml->jobs[i].on_exit_ref = LUA_NOREF;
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

    /* Register mag.Proc metatable. */
    luaL_newmetatable(L, MAG_LUA_PROC_MT);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
#if LUA_VERSION_NUM == 501
    luaL_register(L, NULL, mag_proc_methods);
#else
    luaL_setfuncs(L, mag_proc_methods, 0);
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
    ed->event_handler = lua_event_callback;
    ed->event_ctx = ml;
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
        if (ml->ed->event_ctx == ml) {
            ml->ed->event_handler = NULL;
            ml->ed->event_ctx = NULL;
        }
    }
    for (size_t i = 0; i < MAG_LUA_MAX_JOBS; i++) {
        job_cleanup(ml, &ml->jobs[i], true);
    }
    for (size_t i = 0; i < ml->cmd_count; i++) {
        free(ml->cmds[i].name);
        free(ml->cmds[i].desc);
    }
    free(ml->cmds);
    free(ml->evts);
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

    char path_buf[1024];

    /* 1. Optional runtime default script ($MAGNES_RUNTIME, ./runtime, or installed). */
    const char *rt_dir = getenv("MAGNES_RUNTIME");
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

    /* 2. Autoload ~/.config/mag/plugins/ scripts and add to package.path. */
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char config_dir[768];
    config_dir[0] = '\0';
    if (xdg != NULL && xdg[0] != '\0') {
        snprintf(config_dir, sizeof(config_dir), "%s/mag", xdg);
    } else if (home != NULL && home[0] != '\0') {
        snprintf(config_dir, sizeof(config_dir), "%s/.config/mag", home);
    }

    if (config_dir[0] != '\0') {
        snprintf(path_buf, sizeof(path_buf), "%s/plugins", config_dir);
        (void)mag_lua_load_plugins_dir(ml, path_buf);

        /* 3. User init.lua (loaded after plugins so user can configure them). */
        snprintf(path_buf, sizeof(path_buf), "%s/init.lua", config_dir);
        if (access(path_buf, R_OK) == 0) {
            return mag_lua_load_file(ml, path_buf);
        }
    }

    return MAG_OK;
}
