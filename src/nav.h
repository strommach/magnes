#ifndef MAGNES_NAV_H
#define MAGNES_NAV_H

#include "editor.h"
#include "magnes.h"
#include "render.h"
#include "term.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Injectable picker function for headless testing (NULL uses real fzf TTY). */
typedef mag_status (*mag_nav_picker_fn)(const char *shell_cmd,
                                        const char *stdin_data,
                                        size_t stdin_len,
                                        mag_strbuf *out_selected,
                                        int *out_exit_code, void *ctx);

typedef struct mag_nav_ctx {
    mag_term *term;
    mag_renderer *renderer;
    mag_screen *screen;
    mag_nav_picker_fn custom_picker;
    void *custom_ctx;
} mag_nav_ctx;

/* Opens path in ed->bufmgr and jumps to 1-based (line, col) if > 0. */
mag_status mag_nav_open_location(mag_editor *ed, const char *path,
                                 size_t line_1based, size_t col_1based);

/* Pure parsers & formatters (unit-testable without a TTY). */
bool mag_nav_parse_vimgrep(const char *line, char *out_path, size_t path_cap,
                           size_t *out_line, size_t *out_col);
mag_status mag_nav_format_mru_buffers(const mag_bufmgr *mgr, mag_strbuf *out);
bool mag_nav_parse_buffer_choice(const char *fzf_output, uint64_t *out_id,
                                 bool *out_delete);

/* Interactive navigation entry points (<Space>f, <Space>/, <Space>b). */
mag_status mag_nav_find_files(mag_editor *ed, mag_nav_ctx *ctx);
mag_status mag_nav_live_grep(mag_editor *ed, mag_nav_ctx *ctx);
mag_status mag_nav_switch_buffer(mag_editor *ed, mag_nav_ctx *ctx);

/* Wires navigation handlers into ed->nav_handler. */
void mag_nav_attach(mag_editor *ed, mag_nav_ctx *ctx);

#endif /* MAGNES_NAV_H */
