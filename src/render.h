#ifndef MAGNES_RENDER_H
#define MAGNES_RENDER_H

#include "editor.h"
#include "term.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct mag_renderer {
    uint64_t last_buf_id;
    size_t last_top_line;
    size_t last_left_col;
    size_t last_width;
    size_t last_height;
    size_t last_gutter_width;
    size_t last_cursor_line;
    mag_mode last_mode;
    size_t last_sel_count;
    size_t last_primary_anchor;
    size_t last_primary_head;
    bool last_had_which_key;
    bool last_had_popup;
    bool last_had_picker;
    bool force_full;

    /* Telemetry for tests/diagnostics: viewport rows repainted on last draw. */
    size_t last_rows_painted;
    bool last_which_key_visible;
    bool last_popup_visible;
    bool last_picker_visible;
} mag_renderer;

void mag_renderer_init(mag_renderer *r);
void mag_renderer_invalidate(mag_renderer *r);

/* Renders viewport (damage-driven), statusline, command bar, cursor shape,
 * and floating Kakoune-style which-key card into scr->back. */
void mag_renderer_draw(mag_renderer *r, const mag_editor *ed, mag_screen *scr);

#endif /* MAGNES_RENDER_H */
