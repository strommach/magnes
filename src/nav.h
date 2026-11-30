#ifndef MAGNES_NAV_H
#define MAGNES_NAV_H

#include "editor.h"
#include "magnes.h"
#include "term.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum mag_picker_kind {
    MAG_PICKER_NONE = 0,
    MAG_PICKER_FILES = 1,
    MAG_PICKER_GREP = 2,
    MAG_PICKER_BUFFERS = 3
} mag_picker_kind;

#define MAG_PICKER_HL_MAX 64u

typedef struct mag_picker_row {
    const char *prefix;
    size_t prefix_len;
    const char *text;
    size_t text_len;
    uint32_t hl_pos[MAG_PICKER_HL_MAX];
    size_t hl_count;
    size_t hl_span_start;
    size_t hl_span_end;
    bool is_dirty;
} mag_picker_row;

typedef struct mag_picker_preview {
    char title[256];
    char **lines;
    size_t line_count;
    size_t first_line_1based;
    size_t focus_line_1based;
} mag_picker_preview;

typedef struct mag_nav_state mag_nav_state;

typedef struct mag_nav_ctx {
    const char *root_dir; /* Workspace root for files/grep (NULL => ".") */
    mag_nav_state *state; /* Internal builtin picker state (managed by nav) */
} mag_nav_ctx;

/* Lifecycle helpers (zero-initialized mag_nav_ctx is also valid). */
void mag_nav_init(mag_nav_ctx *ctx);
void mag_nav_cleanup(mag_nav_ctx *ctx);

/* Opens path in ed->bufmgr and jumps to 1-based (line, col) if > 0. */
mag_status mag_nav_open_location(mag_editor *ed, const char *path,
                                 size_t line_1based, size_t col_1based);

/* Pure parsers & formatters (unit-testable without a TTY). */
bool mag_nav_parse_vimgrep(const char *line, char *out_path, size_t path_cap,
                           size_t *out_line, size_t *out_col);
mag_status mag_nav_format_mru_buffers(const mag_bufmgr *mgr, mag_strbuf *out);
bool mag_nav_parse_buffer_choice(const char *picker_output, uint64_t *out_id,
                                 bool *out_delete);

/* Interactive builtin navigation entry points (<Space>f, <Space>/, <Space>b). */
mag_status mag_nav_find_files(mag_editor *ed, mag_nav_ctx *ctx);
mag_status mag_nav_live_grep(mag_editor *ed, mag_nav_ctx *ctx);
mag_status mag_nav_switch_buffer(mag_editor *ed, mag_nav_ctx *ctx);
void mag_nav_close(mag_editor *ed);

/* Read-only picker state inspection for renderer & tests. */
bool mag_nav_is_open(const mag_editor *ed);
mag_picker_kind mag_nav_picker_kind(const mag_editor *ed);
const char *mag_nav_picker_title(const mag_editor *ed);
const char *mag_nav_picker_prompt(const mag_editor *ed);
const char *mag_nav_picker_hint(const mag_editor *ed);
const char *mag_nav_picker_query(const mag_editor *ed, size_t *out_len,
                                 size_t *out_cursor);
const char *mag_nav_picker_notice(const mag_editor *ed, bool *out_is_error);
size_t mag_nav_picker_total_count(const mag_editor *ed);
size_t mag_nav_picker_match_count(const mag_editor *ed);
size_t mag_nav_picker_selected(const mag_editor *ed);
size_t mag_nav_picker_scroll(const mag_editor *ed);
void mag_nav_picker_set_visible_rows(const mag_editor *ed, size_t visible_rows);
bool mag_nav_picker_get_row(const mag_editor *ed, size_t match_idx,
                            mag_picker_row *out_row);
const mag_picker_preview *mag_nav_picker_get_preview(const mag_editor *ed);

/* Wires builtin navigation & modal picker handlers into ed. */
void mag_nav_attach(mag_editor *ed, mag_nav_ctx *ctx);

#endif /* MAGNES_NAV_H */
