#ifndef MAGNES_LUA_API_H
#define MAGNES_LUA_API_H

#include "editor.h"
#include "magnes.h"

typedef struct mag_lua mag_lua;

/* Creates an embedded LuaJIT plugin host attached to ed (registers global `mag`
 * table and wires ed->lua_handler and ed->cmd_handler). */
mag_lua *mag_lua_create(mag_editor *ed);
void mag_lua_destroy(mag_lua *ml);

/* Executes a Lua chunk or file cleanly (errors surface in ed->status_msg). */
mag_status mag_lua_exec_string(mag_lua *ml, const char *code,
                               const char *chunk_name);
mag_status mag_lua_load_file(mag_lua *ml, const char *path);

/* Loads runtime/default_init.lua (if found) and ~/.config/mag/init.lua
 * (or $XDG_CONFIG_HOME/mag/init.lua) if present. */
mag_status mag_lua_load_default_configs(mag_lua *ml);

#endif /* MAGNES_LUA_API_H */
