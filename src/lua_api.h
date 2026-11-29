#ifndef MAGNES_LUA_API_H
#define MAGNES_LUA_API_H

#include "editor.h"
#include "magnes.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct mag_lua mag_lua;

/* Creates an embedded LuaJIT plugin host attached to ed (registers global `mag`
 * table and wires keymap, command, and lifecycle event callbacks). */
mag_lua *mag_lua_create(mag_editor *ed);
void mag_lua_destroy(mag_lua *ml);

/* Executes a Lua chunk or file cleanly (errors surface in ed->status_msg). */
mag_status mag_lua_exec_string(mag_lua *ml, const char *code,
                               const char *chunk_name);
mag_status mag_lua_load_file(mag_lua *ml, const char *path);

/* Loads all Lua plugin files in dir_path in sorted order. */
mag_status mag_lua_load_plugins_dir(mag_lua *ml, const char *dir_path);

/* Loads runtime/default_init.lua, ~/.config/mag/plugins/ scripts, and
 * ~/.config/mag/init.lua (respecting XDG_CONFIG_HOME and MAGNES_RUNTIME). */
mag_status mag_lua_load_default_configs(mag_lua *ml);

/* Polls non-blocking async jobs created via mag.spawn() and dispatches Lua
 * callbacks (on_stdout/on_stderr/on_exit). Returns true if any event ran. */
bool mag_lua_poll_jobs(mag_lua *ml, int timeout_ms);
size_t mag_lua_active_jobs(const mag_lua *ml);

#endif /* MAGNES_LUA_API_H */
