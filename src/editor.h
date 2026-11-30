#ifndef MAGNES_EDITOR_H
#define MAGNES_EDITOR_H

#include "buffer.h"
#include "keymap.h"
#include "magnes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum mag_action {
    MAG_ACT_NONE = 0,

    /* Motions */
    MAG_ACT_LEFT,
    MAG_ACT_DOWN,
    MAG_ACT_UP,
    MAG_ACT_RIGHT,
    MAG_ACT_WORD_NEXT,
    MAG_ACT_WORD_PREV,
    MAG_ACT_WORD_END,
    MAG_ACT_BIGWORD_NEXT,
    MAG_ACT_BIGWORD_PREV,
    MAG_ACT_BIGWORD_END,
    MAG_ACT_PARA_PREV,
    MAG_ACT_PARA_NEXT,
    MAG_ACT_MATCH_BRACKET,
    MAG_ACT_VIEW_TOP,
    MAG_ACT_VIEW_MID,
    MAG_ACT_VIEW_BOT,
    MAG_ACT_SEARCH_WORD_FWD,
    MAG_ACT_SEARCH_WORD_BWD,
    MAG_ACT_LINE_START,
    MAG_ACT_LINE_FIRST_NONBLANK,
    MAG_ACT_LINE_END,
    MAG_ACT_FILE_TOP,
    MAG_ACT_FILE_END,
    MAG_ACT_FIND_FWD,
    MAG_ACT_FIND_BWD,
    MAG_ACT_TILL_FWD,
    MAG_ACT_TILL_BWD,
    MAG_ACT_FIND_REPEAT,
    MAG_ACT_FIND_REPEAT_REV,
    MAG_ACT_HALF_PAGE_DOWN,
    MAG_ACT_HALF_PAGE_UP,
    MAG_ACT_PAGE_DOWN,
    MAG_ACT_PAGE_UP,

    /* Text Objects (work in Select mode and with d/c/y operators) */
    MAG_ACT_OBJ_INNER_WORD,
    MAG_ACT_OBJ_AROUND_WORD,
    MAG_ACT_OBJ_INNER_BIGWORD,
    MAG_ACT_OBJ_AROUND_BIGWORD,
    MAG_ACT_OBJ_INNER_PARA,
    MAG_ACT_OBJ_AROUND_PARA,
    MAG_ACT_OBJ_INNER_PAREN,
    MAG_ACT_OBJ_AROUND_PAREN,
    MAG_ACT_OBJ_INNER_BRACKET,
    MAG_ACT_OBJ_AROUND_BRACKET,
    MAG_ACT_OBJ_INNER_BRACE,
    MAG_ACT_OBJ_AROUND_BRACE,
    MAG_ACT_OBJ_INNER_ANGLE,
    MAG_ACT_OBJ_AROUND_ANGLE,
    MAG_ACT_OBJ_INNER_DQUOTE,
    MAG_ACT_OBJ_AROUND_DQUOTE,
    MAG_ACT_OBJ_INNER_SQUOTE,
    MAG_ACT_OBJ_AROUND_SQUOTE,
    MAG_ACT_OBJ_INNER_BQUOTE,
    MAG_ACT_OBJ_AROUND_BQUOTE,

    /* Insert & Editing */
    MAG_ACT_INSERT,
    MAG_ACT_INSERT_LINE_START,
    MAG_ACT_APPEND,
    MAG_ACT_APPEND_LINE_END,
    MAG_ACT_OPEN_BELOW,
    MAG_ACT_OPEN_ABOVE,
    MAG_ACT_UNDO,
    MAG_ACT_REDO,
    MAG_ACT_OP_DELETE,
    MAG_ACT_OP_CHANGE,
    MAG_ACT_OP_YANK,
    MAG_ACT_DELETE_CHAR,
    MAG_ACT_DELETE_TO_EOL,
    MAG_ACT_CHANGE_TO_EOL,
    MAG_ACT_YANK_TO_EOL,
    MAG_ACT_PASTE_AFTER,
    MAG_ACT_PASTE_BEFORE,
    MAG_ACT_JOIN_LINES,
    MAG_ACT_REPLACE_CHAR,

    /* Selection & Multi-cursor */
    MAG_ACT_SELECT_CHAR,
    MAG_ACT_SELECT_LINE,
    MAG_ACT_EXTEND_LINE,
    MAG_ACT_COLLAPSE_SEL,
    MAG_ACT_MULTI_NEXT,
    MAG_ACT_MC_ADD_ABOVE,
    MAG_ACT_MC_ADD_BELOW,
    MAG_ACT_MC_ALL_WORD,
    MAG_ACT_MC_ALL_SEARCH,
    MAG_ACT_MC_NEXT_PRIMARY,
    MAG_ACT_MC_PREV_PRIMARY,
    MAG_ACT_MC_KEEP_PRIMARY,
    MAG_ACT_MC_REMOVE_PRIMARY,
    MAG_ACT_MC_REMOVE_FIRST,
    MAG_ACT_MC_REMOVE_LAST,

    /* Prompts, Search, Buffers, Hooks */
    MAG_ACT_PROMPT_COMMAND,
    MAG_ACT_PROMPT_SEARCH,
    MAG_ACT_SEARCH_NEXT,
    MAG_ACT_SEARCH_PREV,
    MAG_ACT_PROMPT_PIPE_FILTER,
    MAG_ACT_PROMPT_PIPE_INSERT,
    MAG_ACT_PROMPT_PIPE_RUN,
    MAG_ACT_NAV_FILES,
    MAG_ACT_NAV_GREP,
    MAG_ACT_NAV_BUFFERS,
    MAG_ACT_BUF_ALT,
    MAG_ACT_BUF_NEXT,
    MAG_ACT_BUF_PREV
} mag_action;

typedef enum mag_operator {
    MAG_OP_NONE = 0,
    MAG_OP_DELETE = 1,
    MAG_OP_CHANGE = 2,
    MAG_OP_YANK = 3
} mag_operator;

typedef enum mag_prompt_kind {
    MAG_PROMPT_NONE = 0,
    MAG_PROMPT_COMMAND = 1,
    MAG_PROMPT_SEARCH = 2,
    MAG_PROMPT_PIPE_FILTER = 3,
    MAG_PROMPT_PIPE_INSERT = 4,
    MAG_PROMPT_PIPE_RUN = 5
} mag_prompt_kind;

typedef enum mag_char_wait {
    MAG_CHAR_WAIT_NONE = 0,
    MAG_CHAR_WAIT_FIND_FWD,
    MAG_CHAR_WAIT_FIND_BWD,
    MAG_CHAR_WAIT_TILL_FWD,
    MAG_CHAR_WAIT_TILL_BWD,
    MAG_CHAR_WAIT_REPLACE
} mag_char_wait;

typedef struct mag_editor mag_editor;

/* Extension callbacks for Phase 3 (pipe), Phase 4 (nav), Phase 5 (Lua). */
typedef mag_status (*mag_pipe_handler_fn)(mag_editor *ed,
                                          mag_prompt_kind kind,
                                          const char *shell_cmd, void *ctx);
typedef mag_status (*mag_nav_handler_fn)(mag_editor *ed, mag_action nav_action,
                                         void *ctx);
typedef mag_status (*mag_picker_key_fn)(mag_editor *ed, mag_key key, void *ctx);
typedef void (*mag_picker_cleanup_fn)(void *ctx);
typedef mag_status (*mag_lua_handler_fn)(mag_editor *ed, int lua_ref,
                                         void *ctx);
typedef bool (*mag_cmd_handler_fn)(mag_editor *ed, const char *name,
                                   const char *arg, void *ctx);
typedef mag_status (*mag_shell_handler_fn)(mag_editor *ed,
                                           const char *shell_cmd,
                                           const char *scratch_name,
                                           bool always_open_scratch, void *ctx);

typedef enum mag_event_kind {
    MAG_EVT_BUF_OPEN = 0,
    MAG_EVT_BUF_SAVE = 1,
    MAG_EVT_BUF_CHANGE = 2,
    MAG_EVT_MODE_CHANGE = 3,
    MAG_EVT_CURSOR_MOVE = 4
} mag_event_kind;

typedef void (*mag_event_handler_fn)(mag_editor *ed, mag_event_kind kind,
                                     uint64_t buf_id,
                                     const ec_edit_delta *delta,
                                     mag_mode prev_mode, void *ctx);

#define MAG_PENDING_MAX 16
#define MAG_PROMPT_MAX 1024
#define MAG_STATUS_MAX 256
#define MAG_POPUP_TITLE_MAX 128

struct mag_editor {
    mag_bufmgr *bufmgr;
    mag_keymap *keymap;

    mag_mode mode;
    bool select_linewise;
    bool should_quit;

    /* Count prefix, pending operator, char-arg wait, and keymap prefix. */
    size_t count;
    mag_operator pending_op;
    mag_char_wait char_wait;
    mag_key pending_keys[MAG_PENDING_MAX];
    size_t pending_len;

    /* Insert-mode lazy undo transaction state. */
    bool insert_tx_open;

    /* Last f/F/t/T search for ; and , repeat. */
    mag_char_wait last_find_kind;
    uint32_t last_find_cp;

    /* Unnamed yank/delete register. */
    char *reg_data;
    size_t reg_len;
    bool reg_linewise;

    /* Search pattern state. */
    char *search_query;

    /* Command/search/pipe prompt line state. */
    mag_prompt_kind prompt_kind;
    mag_mode prompt_prev_mode;
    char prompt_buf[MAG_PROMPT_MAX];
    size_t prompt_len;

    /* Status message for UI & diagnostics. */
    char status_msg[MAG_STATUS_MAX];
    bool status_is_error;

    /* Floating popup overlay (hover docs, diagnostics, plugin info cards). */
    bool popup_visible;
    char popup_title[MAG_POPUP_TITLE_MAX];
    char **popup_lines;
    size_t popup_line_count;

    /* Optional hooks for later phases & plugins. */
    mag_pipe_handler_fn pipe_handler;
    void *pipe_ctx;
    mag_nav_handler_fn nav_handler;
    void *nav_ctx;
    bool picker_active;
    mag_picker_key_fn picker_key_handler;
    mag_picker_cleanup_fn picker_cleanup;
    void *picker_ctx;
    mag_lua_handler_fn lua_handler;
    void *lua_ctx;
    mag_cmd_handler_fn cmd_handler;
    void *cmd_ctx;
    mag_shell_handler_fn shell_handler;
    void *shell_ctx;
    mag_event_handler_fn event_handler;
    void *event_ctx;
    mag_event_handler_fn syntax_handler;
    void *syntax_ctx;
};

mag_editor *mag_editor_create(size_t view_width, size_t view_height);
void mag_editor_destroy(mag_editor *ed);

/* Floating popup overlay helpers (used by plugins/LSP hover/diagnostics). */
mag_status mag_editor_show_popup(mag_editor *ed, const char *title,
                                 const char *const *lines, size_t line_count);
void mag_editor_close_popup(mag_editor *ed);

/* Registers default ergonomic Vim/Kakoune keybindings into ed->keymap. */
void mag_editor_register_default_keymaps(mag_editor *ed);

/* Convenience accessors. */
mag_buffer *mag_editor_current_buf(const mag_editor *ed);
void mag_editor_set_status(mag_editor *ed, bool is_error, const char *fmt, ...);

/* Core event dispatch. */
void mag_editor_handle_key(mag_editor *ed, mag_key key);
mag_status mag_editor_feed_keys(mag_editor *ed, const char *seq);
mag_status mag_editor_exec_command(mag_editor *ed, const char *cmdline);

/* Queries live which-key entries when a prefix key sequence is pending. */
size_t mag_editor_which_key(const mag_editor *ed,
                            mag_which_key_entry *out_entries, size_t cap,
                            const char **out_title);

#endif /* MAGNES_EDITOR_H */
