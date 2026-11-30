#include "render.h"
#include "nav.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAG_TAB_STOP 4u

/* Minimalist slate + warm amber truecolor palette (default bg for text). */
static mag_style style_text(void) {
    return mag_style_default();
}

static mag_style style_gutter(bool is_current_line) {
    if (is_current_line) {
        return mag_style_make(mag_rgb_make(249, 226, 175), mag_rgb_none(),
                              MAG_ATTR_BOLD);
    }
    return mag_style_make(mag_rgb_make(108, 112, 134), mag_rgb_none(), 0);
}

static mag_style style_tilde(void) {
    return mag_style_make(mag_rgb_make(69, 71, 90), mag_rgb_none(), 0);
}

static mag_style style_search_hl(void) {
    return mag_style_make(mag_rgb_make(30, 30, 46), mag_rgb_make(249, 226, 175),
                          MAG_ATTR_BOLD);
}

static mag_style style_selection(void) {
    return mag_style_make(mag_rgb_none(), mag_rgb_make(59, 66, 97), 0);
}

static mag_style style_secondary_cursor(void) {
    return mag_style_make(mag_rgb_make(30, 30, 46), mag_rgb_make(137, 180, 250),
                          MAG_ATTR_BOLD);
}

static mag_style style_status_bar(void) {
    return mag_style_make(mag_rgb_make(205, 214, 244),
                          mag_rgb_make(36, 40, 59), 0);
}

static mag_style style_status_dim(void) {
    return mag_style_make(mag_rgb_make(147, 153, 178),
                          mag_rgb_make(36, 40, 59), 0);
}

static mag_style style_status_dirty(void) {
    return mag_style_make(mag_rgb_make(249, 226, 175),
                          mag_rgb_make(36, 40, 59), MAG_ATTR_BOLD);
}

static mag_style style_mode_badge(mag_mode mode) {
    mag_rgb ink = mag_rgb_make(24, 24, 37);
    switch (mode) {
    case MAG_MODE_INSERT:
        return mag_style_make(ink, mag_rgb_make(166, 227, 161), MAG_ATTR_BOLD);
    case MAG_MODE_SELECT:
        return mag_style_make(ink, mag_rgb_make(249, 226, 175), MAG_ATTR_BOLD);
    case MAG_MODE_COMMAND:
        return mag_style_make(ink, mag_rgb_make(203, 166, 247), MAG_ATTR_BOLD);
    case MAG_MODE_NORMAL:
    default:
        return mag_style_make(ink, mag_rgb_make(137, 180, 250), MAG_ATTR_BOLD);
    }
}

static mag_style style_prompt_prefix(void) {
    return mag_style_make(mag_rgb_make(203, 166, 247), mag_rgb_none(),
                          MAG_ATTR_BOLD);
}

static mag_style style_status_err(void) {
    return mag_style_make(mag_rgb_make(243, 139, 168), mag_rgb_none(),
                          MAG_ATTR_BOLD);
}

static mag_style style_wk_border(void) {
    return mag_style_make(mag_rgb_make(108, 112, 134),
                          mag_rgb_make(30, 30, 46), 0);
}

static mag_style style_wk_title(void) {
    return mag_style_make(mag_rgb_make(137, 180, 250),
                          mag_rgb_make(30, 30, 46), MAG_ATTR_BOLD);
}

static mag_style style_wk_key(void) {
    return mag_style_make(mag_rgb_make(249, 226, 175),
                          mag_rgb_make(30, 30, 46), MAG_ATTR_BOLD);
}

static mag_style style_wk_desc(bool is_group) {
    if (is_group) {
        return mag_style_make(mag_rgb_make(137, 180, 250),
                              mag_rgb_make(30, 30, 46), 0);
    }
    return mag_style_make(mag_rgb_make(205, 214, 244),
                          mag_rgb_make(30, 30, 46), 0);
}

static mag_style style_for_hl_tag(uint32_t tag) {
    switch ((mag_hl_tag)tag) {
    case MAG_HL_KEYWORD:
        return mag_style_make(mag_rgb_make(203, 166, 247), mag_rgb_none(),
                              MAG_ATTR_BOLD);
    case MAG_HL_STRING:
        return mag_style_make(mag_rgb_make(166, 227, 161), mag_rgb_none(), 0);
    case MAG_HL_COMMENT:
        return mag_style_make(mag_rgb_make(108, 112, 134), mag_rgb_none(),
                              MAG_ATTR_ITALIC);
    case MAG_HL_NUMBER:
        return mag_style_make(mag_rgb_make(250, 179, 135), mag_rgb_none(), 0);
    case MAG_HL_TYPE:
        return mag_style_make(mag_rgb_make(249, 226, 175), mag_rgb_none(), 0);
    case MAG_HL_FUNCTION:
        return mag_style_make(mag_rgb_make(137, 180, 250), mag_rgb_none(), 0);
    case MAG_HL_OPERATOR:
        return mag_style_make(mag_rgb_make(148, 226, 213), mag_rgb_none(), 0);
    case MAG_HL_DIAG_ERROR:
        return mag_style_make(mag_rgb_make(243, 139, 168), mag_rgb_none(),
                              MAG_ATTR_UNDERLINE | MAG_ATTR_BOLD);
    case MAG_HL_DIAG_WARN:
        return mag_style_make(mag_rgb_make(249, 226, 175), mag_rgb_none(),
                              MAG_ATTR_UNDERLINE);
    case MAG_HL_DIAG_INFO:
        return mag_style_make(mag_rgb_make(137, 180, 250), mag_rgb_none(),
                              MAG_ATTR_UNDERLINE);
    case MAG_HL_DIFF_ADD:
        return mag_style_make(mag_rgb_make(166, 227, 161), mag_rgb_none(), 0);
    case MAG_HL_DIFF_DEL:
        return mag_style_make(mag_rgb_make(243, 139, 168), mag_rgb_none(), 0);
    case MAG_HL_NONE:
    default:
        return style_text();
    }
}

/* --------------------------------------------------------------------------
 * Geometry & Highlight Helpers
 * -------------------------------------------------------------------------- */

static size_t compute_gutter_width(size_t line_count) {
    size_t digits = 1;
    size_t n = line_count;
    while (n >= 10) {
        n /= 10;
        digits++;
    }
    if (digits < 3) {
        digits = 3;
    }
    return digits + 2; /* e.g., "  1 " plus subtle separator space */
}

static size_t visual_col_for_byte(const ec_doc *doc, size_t line,
                                  size_t byte_col) {
    ec_range lr;
    if (ec_doc_line_range(doc, line, false, &lr) != EC_OK) {
        return 0;
    }
    size_t line_len = lr.end - lr.start;
    if (byte_col > line_len) {
        byte_col = line_len;
    }
    if (byte_col == 0) {
        return 0;
    }

    char stack_buf[512];
    char *buf = stack_buf;
    if (byte_col > sizeof(stack_buf)) {
        buf = (char *)malloc(byte_col);
        if (buf == NULL) {
            return byte_col;
        }
    }

    size_t got = ec_doc_copy(doc, lr.start, buf, byte_col);
    size_t vcol = 0;
    size_t pos = 0;
    while (pos < got) {
        if (buf[pos] == '\t') {
            vcol += MAG_TAB_STOP - (vcol % MAG_TAB_STOP);
            pos++;
        } else {
            uint32_t cp = 0;
            size_t step = ec_utf8_decode(buf + pos, got - pos, &cp);
            pos += step > 0 ? step : 1;
            vcol++;
        }
    }

    if (buf != stack_buf) {
        free(buf);
    }
    return vcol;
}

static bool style_from_marks(size_t byte_off, const ec_extmark *marks,
                             size_t count, mag_style *out_style) {
    bool found_search = false;
    bool found_diag = false;
    uint32_t diag_tag = 0;
    bool found_syntax = false;
    uint32_t syntax_tag = 0;

    for (size_t i = 0; i < count; i++) {
        if (byte_off < marks[i].start || byte_off >= marks[i].end) {
            continue;
        }
        if (marks[i].ns == MAG_MARK_NS_SEARCH) {
            found_search = true;
        } else if (marks[i].ns == MAG_MARK_NS_DIAG) {
            found_diag = true;
            diag_tag = marks[i].tag;
        } else if (marks[i].tag != 0) {
            found_syntax = true;
            syntax_tag = marks[i].tag;
        }
    }

    if (found_search) {
        *out_style = style_search_hl();
        return true;
    }
    if (found_diag && diag_tag != 0) {
        *out_style = style_for_hl_tag(diag_tag);
        return true;
    }
    if (found_syntax) {
        *out_style = style_for_hl_tag(syntax_tag);
        return true;
    }
    return false;
}

static bool byte_in_selection(const mag_editor *ed, const mag_buffer *buf,
                              size_t byte_off, bool *out_is_secondary_head) {
    *out_is_secondary_head = false;
    size_t cnt = ec_sel_count(buf->sel);
    size_t primary = ec_sel_primary_index(buf->sel);

    for (size_t i = 0; i < cnt; i++) {
        ec_cursor c = ec_sel_get(buf->sel, i);
        if (i != primary && byte_off == c.head) {
            *out_is_secondary_head = true;
            return true;
        }
        if (ed->mode == MAG_MODE_SELECT) {
            ec_range r = ec_cursor_range(c);
            if (ed->select_linewise) {
                ec_pos ps;
                ec_pos pe;
                ec_range lrs;
                ec_range lre;
                if (ec_doc_byte_to_pos(buf->doc, r.start, &ps) == EC_OK &&
                    ec_doc_byte_to_pos(buf->doc, r.end, &pe) == EC_OK &&
                    ec_doc_line_range(buf->doc, ps.line, true, &lrs) == EC_OK &&
                    ec_doc_line_range(buf->doc, pe.line, true, &lre) == EC_OK) {
                    if (byte_off >= lrs.start && byte_off < lre.end) {
                        return true;
                    }
                }
            } else {
                size_t end_excl = r.end < ec_doc_byte_len(buf->doc)
                                      ? ec_doc_next_char(buf->doc, r.end)
                                      : r.end;
                if (byte_off >= r.start && byte_off < end_excl) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void render_viewport_row(const mag_editor *ed, const mag_buffer *buf,
                                mag_screen *scr, size_t screen_row,
                                size_t doc_line, size_t gutter_w,
                                size_t left_col, size_t active_line) {
    mag_screen_clear_row(scr, screen_row, style_text());

    size_t total_lines = ec_doc_line_count(buf->doc);
    if (doc_line >= total_lines) {
        mag_screen_put_cell(scr, screen_row, 0, '~', style_tilde());
        return;
    }

    /* Render right-aligned line number in gutter. */
    char num_buf[24];
    int digits_w = (int)(gutter_w >= 2 ? gutter_w - 2 : 1);
    snprintf(num_buf, sizeof(num_buf), "%*zu ", digits_w, doc_line + 1);
    (void)mag_screen_put_str(scr, screen_row, 0, gutter_w, num_buf,
                             style_gutter(doc_line == active_line));

    if (gutter_w >= scr->width) {
        return;
    }

    ec_range lr;
    if (ec_doc_line_range(buf->doc, doc_line, false, &lr) != EC_OK) {
        return;
    }

    size_t line_len = lr.end - lr.start;
    if (line_len == 0) {
        bool sec_head = false;
        if (byte_in_selection(ed, buf, lr.start, &sec_head)) {
            mag_screen_put_cell(scr, screen_row, gutter_w, ' ',
                                sec_head ? style_secondary_cursor()
                                         : style_selection());
        }
        return;
    }

    /* Cap per-line copy so a multi-megabyte minified line stays O(screen_w). */
    size_t max_bytes = (left_col + scr->width + 16) * 4;
    size_t read_len = line_len < max_bytes ? line_len : max_bytes;
    char stack_line[1024];
    char *line = stack_line;
    if (read_len > sizeof(stack_line)) {
        line = (char *)malloc(read_len);
        if (line == NULL) {
            return;
        }
    }
    size_t got = ec_doc_copy(buf->doc, lr.start, line, read_len);

    ec_extmark line_marks[256];
    ec_range qrange;
    qrange.start = lr.start;
    qrange.end = lr.start + got;
    size_t mcount = ec_marks_query(buf->marks, qrange, 0, false, line_marks,
                                   256);
    if (mcount > 256) {
        mcount = 256;
    }

    size_t vcol = 0;
    size_t pos = 0;
    size_t text_cols = scr->width - gutter_w;

    while (pos < got) {
        size_t abs_byte = lr.start + pos;
        bool sec_head = false;
        bool in_sel = byte_in_selection(ed, buf, abs_byte, &sec_head);

        mag_style st = style_text();
        if (sec_head) {
            st = style_secondary_cursor();
        } else if (in_sel) {
            st = style_selection();
        } else {
            (void)style_from_marks(abs_byte, line_marks, mcount, &st);
        }

        if (line[pos] == '\t') {
            size_t spaces = MAG_TAB_STOP - (vcol % MAG_TAB_STOP);
            for (size_t s = 0; s < spaces; s++) {
                if (vcol >= left_col && vcol - left_col < text_cols) {
                    mag_screen_put_cell(scr, screen_row,
                                        gutter_w + (vcol - left_col), ' ', st);
                }
                vcol++;
            }
            pos++;
            continue;
        }

        uint32_t cp = 0;
        size_t step = ec_utf8_decode(line + pos, got - pos, &cp);
        if (step == 0) {
            break;
        }
        if (vcol >= left_col && vcol - left_col < text_cols) {
            mag_screen_put_cell(scr, screen_row, gutter_w + (vcol - left_col),
                                cp, st);
        }
        vcol++;
        pos += step;
        if (vcol >= left_col + text_cols) {
            break;
        }
    }

    /* Render secondary cursor sitting right at EOL (e.g. after 'A' or append). */
    if (vcol >= left_col && vcol - left_col < text_cols) {
        bool sec_eol = false;
        if (byte_in_selection(ed, buf, lr.end, &sec_eol) && sec_eol) {
            mag_screen_put_cell(scr, screen_row, gutter_w + (vcol - left_col),
                                ' ', style_secondary_cursor());
        }
    }

    if (line != stack_line) {
        free(line);
    }
}

/* --------------------------------------------------------------------------
 * Statusline, Command Bar & Floating Kakoune which-key Popup
 * -------------------------------------------------------------------------- */

static void render_statusline(const mag_editor *ed, const mag_buffer *buf,
                              mag_screen *scr, size_t row, ec_pos cur_pos) {
    mag_style bar = style_status_bar();
    mag_screen_clear_row(scr, row, bar);

    size_t col = 0;
    char badge[24];
    snprintf(badge, sizeof(badge), " %s ", mag_mode_name(ed->mode));
    col += mag_screen_put_str(scr, row, col, scr->width - col, badge,
                              style_mode_badge(ed->mode));

    col += mag_screen_put_str(scr, row, col, scr->width - col, " ", bar);
    col += mag_screen_put_str(scr, row, col, scr->width - col,
                              mag_buffer_display_name(buf), bar);

    if (mag_buffer_is_dirty(buf)) {
        col += mag_screen_put_str(scr, row, col, scr->width - col, " [+]",
                                  style_status_dirty());
    }
    if (buf->mmap_backed) {
        col += mag_screen_put_str(scr, row, col, scr->width - col, " [mmap]",
                                  style_status_dim());
    }

    size_t sel_cnt = ec_sel_count(buf->sel);
    if (sel_cnt > 1) {
        char sel_info[32];
        size_t p_idx = ec_sel_primary_index(buf->sel) + 1;
        snprintf(sel_info, sizeof(sel_info), " [%zu/%zu sel]", p_idx, sel_cnt);
        col += mag_screen_put_str(scr, row, col, scr->width - col, sel_info,
                                  style_status_dirty());
    }

    /* Right-hand metadata: pending keys/count, buffer count, Ln/Col, percent. */
    char pending_str[48];
    pending_str[0] = '\0';
    size_t plen = 0;
    if (ed->count > 0) {
        int n = snprintf(pending_str + plen, sizeof(pending_str) - plen, "%zu",
                         ed->count);
        if (n > 0) {
            plen += (size_t)n;
        }
    }
    if (ed->pending_op != MAG_OP_NONE && plen + 2 < sizeof(pending_str)) {
        pending_str[plen++] = (ed->pending_op == MAG_OP_DELETE)
                                  ? 'd'
                                  : ((ed->pending_op == MAG_OP_CHANGE) ? 'c'
                                                                       : 'y');
        pending_str[plen] = '\0';
    }
    for (size_t i = 0; i < ed->pending_len && plen + 8 < sizeof(pending_str);
         i++) {
        char kbuf[24];
        size_t kn = mag_key_format(ed->pending_keys[i], kbuf, sizeof(kbuf));
        if (plen + kn < sizeof(pending_str)) {
            memcpy(pending_str + plen, kbuf, kn);
            plen += kn;
            pending_str[plen] = '\0';
        }
    }

    size_t total_lines = ec_doc_line_count(buf->doc);
    char pct[16];
    if (cur_pos.line == 0) {
        snprintf(pct, sizeof(pct), "Top");
    } else if (cur_pos.line + 1 >= total_lines) {
        snprintf(pct, sizeof(pct), "Bot");
    } else {
        size_t p = ((cur_pos.line + 1) * 100) / total_lines;
        snprintf(pct, sizeof(pct), "%zu%%", p);
    }

    char right[128];
    size_t bcount = mag_bufmgr_count(ed->bufmgr);
    if (pending_str[0] != '\0') {
        snprintf(right, sizeof(right), " %s  buf:%zu  Ln %zu, Col %zu  %s ",
                 pending_str, bcount, cur_pos.line + 1, cur_pos.col + 1, pct);
    } else {
        snprintf(right, sizeof(right), " buf:%zu  Ln %zu, Col %zu  %s ", bcount,
                 cur_pos.line + 1, cur_pos.col + 1, pct);
    }

    size_t rlen = strlen(right);
    if (rlen < scr->width && scr->width - rlen > col) {
        (void)mag_screen_put_str(scr, row, scr->width - rlen, rlen, right,
                                 style_status_dim());
    }
}

static const char *prompt_prefix_str(mag_prompt_kind kind) {
    switch (kind) {
    case MAG_PROMPT_COMMAND:
        return ":";
    case MAG_PROMPT_SEARCH:
        return "/";
    case MAG_PROMPT_PIPE_FILTER:
        return "|";
    case MAG_PROMPT_PIPE_INSERT:
        return "!";
    case MAG_PROMPT_PIPE_RUN:
        return "M-| ";
    case MAG_PROMPT_NONE:
    default:
        return "";
    }
}

static size_t render_command_bar(const mag_editor *ed, mag_screen *scr,
                                 size_t row) {
    mag_screen_clear_row(scr, row, style_text());

    if (ed->mode == MAG_MODE_COMMAND) {
        const char *pfx = prompt_prefix_str(ed->prompt_kind);
        size_t col =
            mag_screen_put_str(scr, row, 0, scr->width, pfx, style_prompt_prefix());
        col += mag_screen_put_str(scr, row, col,
                                  col < scr->width ? scr->width - col : 0,
                                  ed->prompt_buf, style_text());
        return col;
    }

    if (ed->status_msg[0] != '\0') {
        mag_style st =
            ed->status_is_error ? style_status_err() : style_text();
        (void)mag_screen_put_str(scr, row, 0, scr->width, ed->status_msg, st);
    }
    return 0;
}

static bool render_which_key_popup(const mag_editor *ed, mag_screen *scr,
                                   size_t viewport_h) {
    mag_which_key_entry entries[32];
    const char *title = NULL;
    size_t total = mag_editor_which_key(ed, entries, 32, &title);
    if (total == 0 || scr->width < 22 || viewport_h < 4) {
        return false;
    }

    size_t max_rows = viewport_h - 2;
    size_t shown = total < max_rows ? total : max_rows;
    bool truncated = (total > shown);
    if (truncated && shown > 1) {
        shown--;
    }

    size_t max_key_w = 1;
    size_t max_desc_w = 4;
    for (size_t i = 0; i < shown; i++) {
        size_t kl = strlen(entries[i].label);
        size_t dl = entries[i].desc ? strlen(entries[i].desc) : 0;
        if (entries[i].is_group) {
            dl += 1;
        }
        if (kl > max_key_w) {
            max_key_w = kl;
        }
        if (dl > max_desc_w) {
            max_desc_w = dl;
        }
    }

    const char *hdr = (title != NULL && title[0] != '\0') ? title : "keys";
    size_t inner_w = max_key_w + 2 + max_desc_w + 2; /* " key  desc " */
    size_t hdr_min = strlen(hdr) + 4;
    if (inner_w < hdr_min) {
        inner_w = hdr_min;
    }
    if (inner_w + 2 > scr->width - 2) {
        inner_w = scr->width - 4;
    }

    size_t box_w = inner_w + 2;
    size_t box_h = shown + 2 + (truncated ? 1 : 0);
    if (box_h > viewport_h) {
        return false;
    }

    size_t top = viewport_h - box_h;
    size_t left = scr->width - box_w - 1;

    mag_style border = style_wk_border();
    mag_style title_st = style_wk_title();
    mag_style key_st = style_wk_key();

    /* Top border: ╭─ title ───╮ */
    mag_screen_put_cell(scr, top, left, 0x256Du, border); /* ╭ */
    for (size_t c = 1; c + 1 < box_w; c++) {
        mag_screen_put_cell(scr, top, left + c, 0x2500u, border); /* ─ */
    }
    mag_screen_put_cell(scr, top, left + box_w - 1, 0x256Eu, border); /* ╮ */

    char hdr_buf[64];
    snprintf(hdr_buf, sizeof(hdr_buf), " %s ", hdr);
    (void)mag_screen_put_str(scr, top, left + 2,
                             inner_w > 2 ? inner_w - 2 : 0, hdr_buf, title_st);

    /* Body rows */
    for (size_t i = 0; i < shown; i++) {
        size_t r = top + 1 + i;
        mag_screen_put_cell(scr, r, left, 0x2502u, border); /* │ */
        for (size_t c = 1; c + 1 < box_w; c++) {
            mag_screen_put_cell(scr, r, left + c, ' ', border);
        }
        mag_screen_put_cell(scr, r, left + box_w - 1, 0x2502u, border); /* │ */

        (void)mag_screen_put_str(scr, r, left + 2, max_key_w, entries[i].label,
                                 key_st);

        size_t desc_col = left + 2 + max_key_w + 2;
        size_t desc_max = (left + box_w - 2 > desc_col)
                              ? (left + box_w - 2 - desc_col)
                              : 0;
        if (entries[i].is_group && desc_max > 1) {
            mag_screen_put_cell(scr, r, desc_col, '+', style_wk_desc(true));
            (void)mag_screen_put_str(scr, r, desc_col + 1, desc_max - 1,
                                     entries[i].desc, style_wk_desc(true));
        } else {
            (void)mag_screen_put_str(scr, r, desc_col, desc_max,
                                     entries[i].desc, style_wk_desc(false));
        }
    }

    if (truncated) {
        size_t r = top + 1 + shown;
        mag_screen_put_cell(scr, r, left, 0x2502u, border);
        for (size_t c = 1; c + 1 < box_w; c++) {
            mag_screen_put_cell(scr, r, left + c, ' ', border);
        }
        mag_screen_put_cell(scr, r, left + box_w - 1, 0x2502u, border);
        char more[32];
        snprintf(more, sizeof(more), "... (+%zu more)", total - shown);
        (void)mag_screen_put_str(scr, r, left + 2, inner_w - 2, more,
                                 style_wk_title());
    }

    /* Bottom border: ╰─────────╯ */
    size_t bot = top + box_h - 1;
    mag_screen_put_cell(scr, bot, left, 0x2570u, border); /* ╰ */
    for (size_t c = 1; c + 1 < box_w; c++) {
        mag_screen_put_cell(scr, bot, left + c, 0x2500u, border); /* ─ */
    }
    mag_screen_put_cell(scr, bot, left + box_w - 1, 0x256Fu, border); /* ╯ */

    return true;
}

static bool render_info_popup(const mag_editor *ed, mag_screen *scr,
                              size_t viewport_h) {
    if (!ed->popup_visible || ed->popup_line_count == 0 || scr->width < 22 ||
        viewport_h < 4) {
        return false;
    }

    size_t max_rows = viewport_h - 2;
    size_t shown =
        ed->popup_line_count < max_rows ? ed->popup_line_count : max_rows;
    bool truncated = (ed->popup_line_count > shown);
    if (truncated && shown > 1) {
        shown--;
    }

    const char *hdr =
        ed->popup_title[0] != '\0' ? ed->popup_title : "info";
    size_t inner_w = strlen(hdr) + 4;
    for (size_t i = 0; i < shown; i++) {
        size_t ll = strlen(ed->popup_lines[i]) + 2;
        if (ll > inner_w) {
            inner_w = ll;
        }
    }
    size_t max_inner = scr->width > 6 ? scr->width - 6 : 16;
    if (inner_w > max_inner) {
        inner_w = max_inner;
    }

    size_t box_w = inner_w + 2;
    size_t box_h = shown + 2 + (truncated ? 1 : 0);
    if (box_h > viewport_h) {
        return false;
    }

    size_t top = 1;
    if (top + box_h > viewport_h) {
        top = viewport_h - box_h;
    }
    size_t left = scr->width - box_w - 1;

    mag_style border = style_wk_border();
    mag_style title_st = style_wk_title();
    mag_style body_st = style_wk_desc(false);

    mag_screen_put_cell(scr, top, left, 0x256Du, border);
    for (size_t c = 1; c + 1 < box_w; c++) {
        mag_screen_put_cell(scr, top, left + c, 0x2500u, border);
    }
    mag_screen_put_cell(scr, top, left + box_w - 1, 0x256Eu, border);

    char hdr_buf[140];
    snprintf(hdr_buf, sizeof(hdr_buf), " %s ", hdr);
    (void)mag_screen_put_str(scr, top, left + 2,
                             inner_w > 2 ? inner_w - 2 : 0, hdr_buf, title_st);

    for (size_t i = 0; i < shown; i++) {
        size_t r = top + 1 + i;
        mag_screen_put_cell(scr, r, left, 0x2502u, border);
        for (size_t c = 1; c + 1 < box_w; c++) {
            mag_screen_put_cell(scr, r, left + c, ' ', border);
        }
        mag_screen_put_cell(scr, r, left + box_w - 1, 0x2502u, border);
        (void)mag_screen_put_str(scr, r, left + 2,
                                 inner_w > 2 ? inner_w - 2 : 0,
                                 ed->popup_lines[i], body_st);
    }

    if (truncated) {
        size_t r = top + 1 + shown;
        mag_screen_put_cell(scr, r, left, 0x2502u, border);
        for (size_t c = 1; c + 1 < box_w; c++) {
            mag_screen_put_cell(scr, r, left + c, ' ', border);
        }
        mag_screen_put_cell(scr, r, left + box_w - 1, 0x2502u, border);
        char more[32];
        snprintf(more, sizeof(more), "... (+%zu more)",
                 ed->popup_line_count - shown);
        (void)mag_screen_put_str(scr, r, left + 2,
                                 inner_w > 2 ? inner_w - 2 : 0, more, title_st);
    }

    size_t bot = top + box_h - 1;
    mag_screen_put_cell(scr, bot, left, 0x2570u, border);
    for (size_t c = 1; c + 1 < box_w; c++) {
        mag_screen_put_cell(scr, bot, left + c, 0x2500u, border);
    }
    mag_screen_put_cell(scr, bot, left + box_w - 1, 0x256Fu, border);
    return true;
}

/* --------------------------------------------------------------------------
 * Floating Modal Picker Renderer (Files / Live Grep / Buffers)
 * -------------------------------------------------------------------------- */

static bool picker_pos_highlighted(const uint32_t *hl_pos, size_t hl_count,
                                   size_t byte_idx) {
    for (size_t i = 0; i < hl_count; i++) {
        if ((size_t)hl_pos[i] == byte_idx) {
            return true;
        }
    }
    return false;
}

static size_t picker_decode_utf8(const char *s, size_t len, size_t off,
                                 uint32_t *out_cp) {
    unsigned char c0 = (unsigned char)s[off];
    if (c0 < 0x80u) {
        *out_cp = c0;
        return 1;
    }
    if ((c0 & 0xE0u) == 0xC0u && off + 1 < len) {
        *out_cp = ((uint32_t)(c0 & 0x1Fu) << 6) |
                  ((uint32_t)((unsigned char)s[off + 1] & 0x3Fu));
        return 2;
    }
    if ((c0 & 0xF0u) == 0xE0u && off + 2 < len) {
        *out_cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
                  ((uint32_t)((unsigned char)s[off + 1] & 0x3Fu) << 6) |
                  ((uint32_t)((unsigned char)s[off + 2] & 0x3Fu));
        return 3;
    }
    if ((c0 & 0xF8u) == 0xF0u && off + 3 < len) {
        *out_cp = ((uint32_t)(c0 & 0x07u) << 18) |
                  ((uint32_t)((unsigned char)s[off + 1] & 0x3Fu) << 12) |
                  ((uint32_t)((unsigned char)s[off + 2] & 0x3Fu) << 6) |
                  ((uint32_t)((unsigned char)s[off + 3] & 0x3Fu));
        return 4;
    }
    *out_cp = '?';
    return 1;
}

static size_t picker_utf8_col_count(const char *s, size_t byte_len) {
    size_t cols = 0;
    size_t off = 0;
    while (off < byte_len) {
        uint32_t cp = 0;
        off += picker_decode_utf8(s, byte_len, off, &cp);
        cols++;
    }
    return cols;
}

static bool render_picker_modal(const mag_editor *ed, mag_screen *scr,
                                size_t *out_cur_row, size_t *out_cur_col) {
    if (!mag_nav_is_open(ed) || scr->width < 24 || scr->height < 8) {
        return false;
    }

    size_t box_w = (scr->width * 85u) / 100u;
    if (box_w < 52u) {
        box_w = 52u;
    }
    if (box_w > 124u) {
        box_w = 124u;
    }
    if (box_w > scr->width - 2u) {
        box_w = scr->width - 2u;
    }

    size_t box_h = (scr->height * 78u) / 100u;
    if (box_h < 10u) {
        box_h = 10u;
    }
    if (box_h > 34u) {
        box_h = 34u;
    }
    if (box_h > scr->height - 2u) {
        box_h = scr->height - 2u;
    }

    size_t left = (scr->width - box_w) / 2u;
    size_t top = (scr->height - box_h) / 2u;
    size_t bot = top + box_h - 1u;
    size_t inner_w = box_w - 2u;
    size_t list_rows = box_h - 4u; /* top + prompt + divider + bottom */

    bool has_preview = (box_w >= 86u);
    size_t list_w = has_preview ? (inner_w * 52u) / 100u : inner_w;
    size_t div_col = left + 1u + list_w;
    size_t prev_left = div_col + 1u;
    size_t prev_w = has_preview ? (inner_w - list_w - 1u) : 0u;

    mag_nav_picker_set_visible_rows(ed, list_rows);

    mag_rgb bg = mag_rgb_make(30, 30, 46);
    mag_rgb sel_bg = mag_rgb_make(59, 66, 97);
    mag_rgb focus_bg = mag_rgb_make(45, 50, 74);

    mag_style border = mag_style_make(mag_rgb_make(108, 112, 134), bg, 0);
    mag_style title_st =
        mag_style_make(mag_rgb_make(137, 180, 250), bg, MAG_ATTR_BOLD);
    mag_style counter_st = mag_style_make(mag_rgb_make(147, 153, 178), bg, 0);
    mag_style prompt_st =
        mag_style_make(mag_rgb_make(203, 166, 247), bg, MAG_ATTR_BOLD);
    mag_style query_st = mag_style_make(mag_rgb_make(205, 214, 244), bg, 0);
    mag_style notice_ok =
        mag_style_make(mag_rgb_make(166, 227, 161), bg, MAG_ATTR_BOLD);
    mag_style notice_err =
        mag_style_make(mag_rgb_make(243, 139, 168), bg, MAG_ATTR_BOLD);
    mag_style hint_st = mag_style_make(mag_rgb_make(147, 153, 178), bg, 0);

    mag_style row_norm = mag_style_make(mag_rgb_make(205, 214, 244), bg, 0);
    mag_style row_sel =
        mag_style_make(mag_rgb_make(235, 240, 255), sel_bg, MAG_ATTR_BOLD);
    mag_style hl_norm =
        mag_style_make(mag_rgb_make(249, 226, 175), bg, MAG_ATTR_BOLD);
    mag_style hl_sel =
        mag_style_make(mag_rgb_make(249, 226, 175), sel_bg, MAG_ATTR_BOLD);
    mag_style prefix_norm = mag_style_make(mag_rgb_make(137, 180, 250), bg, 0);
    mag_style prefix_sel =
        mag_style_make(mag_rgb_make(137, 180, 250), sel_bg, MAG_ATTR_BOLD);
    mag_style dim_st = mag_style_make(mag_rgb_make(108, 112, 134), bg, 0);
    mag_style prev_text = mag_style_make(mag_rgb_make(186, 194, 222), bg, 0);
    mag_style prev_focus =
        mag_style_make(mag_rgb_make(249, 226, 175), focus_bg, MAG_ATTR_BOLD);
    mag_style prev_focus_ln =
        mag_style_make(mag_rgb_make(249, 226, 175), focus_bg, MAG_ATTR_BOLD);

    /* Top border: ╭─ Title ───────── count ─╮ */
    mag_screen_put_cell(scr, top, left, 0x256Du, border);
    for (size_t c = 1; c + 1 < box_w; c++) {
        mag_screen_put_cell(scr, top, left + c, 0x2500u, border);
    }
    mag_screen_put_cell(scr, top, left + box_w - 1u, 0x256Eu, border);

    char title_buf[128];
    snprintf(title_buf, sizeof(title_buf), " %s ", mag_nav_picker_title(ed));
    (void)mag_screen_put_str(scr, top, left + 2u,
                             inner_w > 2u ? inner_w - 2u : 0u, title_buf,
                             title_st);

    size_t matched = mag_nav_picker_match_count(ed);
    size_t total = mag_nav_picker_total_count(ed);
    char count_buf[64];
    if (mag_nav_picker_kind(ed) == MAG_PICKER_GREP) {
        snprintf(count_buf, sizeof(count_buf), " %zu hits (%zu files) ",
                 matched, total);
    } else {
        snprintf(count_buf, sizeof(count_buf), " %zu / %zu ", matched, total);
    }
    size_t clen = strlen(count_buf);
    if (clen + 4u < inner_w) {
        (void)mag_screen_put_str(scr, top, left + box_w - 2u - clen, clen,
                                 count_buf, counter_st);
    }

    /* Prompt row: │ files> query                       [notice] │ */
    size_t prompt_row = top + 1u;
    mag_screen_put_cell(scr, prompt_row, left, 0x2502u, border);
    for (size_t c = 1; c + 1 < box_w; c++) {
        mag_screen_put_cell(scr, prompt_row, left + c, ' ', border);
    }
    mag_screen_put_cell(scr, prompt_row, left + box_w - 1u, 0x2502u, border);

    const char *prompt = mag_nav_picker_prompt(ed);
    size_t plen = strlen(prompt);
    size_t q_start_col = left + 2u + plen;
    (void)mag_screen_put_str(scr, prompt_row, left + 2u,
                             inner_w > 2u ? inner_w - 2u : 0u, prompt,
                             prompt_st);

    bool notice_err_flag = false;
    const char *notice = mag_nav_picker_notice(ed, &notice_err_flag);
    size_t notice_reserve = 0;
    if (notice != NULL) {
        size_t nlen = strlen(notice);
        if (nlen + 4u < inner_w) {
            notice_reserve = nlen + 2u;
            (void)mag_screen_put_str(scr, prompt_row,
                                     left + box_w - 2u - nlen, nlen, notice,
                                     notice_err_flag ? notice_err : notice_ok);
        }
    }

    size_t qlen = 0;
    size_t qcur = 0;
    const char *query = mag_nav_picker_query(ed, &qlen, &qcur);
    size_t avail_q =
        (inner_w > plen + 3u + notice_reserve)
            ? (inner_w - plen - 3u - notice_reserve)
            : 1u;

    size_t cur_cols = picker_utf8_col_count(query, qcur);
    size_t skip_cols = cur_cols >= avail_q ? (cur_cols - avail_q + 1u) : 0u;
    size_t byte_off = 0;
    size_t col_idx = 0;
    while (byte_off < qlen && col_idx < skip_cols) {
        uint32_t cp = 0;
        byte_off += picker_decode_utf8(query, qlen, byte_off, &cp);
        col_idx++;
    }
    size_t drawn_q = 0;
    while (byte_off < qlen && drawn_q < avail_q) {
        uint32_t cp = 0;
        byte_off += picker_decode_utf8(query, qlen, byte_off, &cp);
        mag_screen_put_cell(scr, prompt_row, q_start_col + drawn_q, cp,
                            query_st);
        drawn_q++;
    }

    if (out_cur_row != NULL) {
        *out_cur_row = prompt_row;
    }
    if (out_cur_col != NULL) {
        *out_cur_col = q_start_col + (cur_cols - skip_cols);
    }

    /* Divider row: ├──────────┬──────────┤ */
    size_t div_row = top + 2u;
    mag_screen_put_cell(scr, div_row, left, 0x251Cu, border);
    for (size_t c = 1; c + 1 < box_w; c++) {
        uint32_t ch =
            (has_preview && left + c == div_col) ? 0x252Cu : 0x2500u;
        mag_screen_put_cell(scr, div_row, left + c, ch, border);
    }
    mag_screen_put_cell(scr, div_row, left + box_w - 1u, 0x2524u, border);

    /* Body rows: results list (left) + optional preview (right). */
    size_t selected = mag_nav_picker_selected(ed);
    size_t scroll = mag_nav_picker_scroll(ed);
    const mag_picker_preview *pv =
        has_preview ? mag_nav_picker_get_preview(ed) : NULL;

    for (size_t i = 0; i < list_rows; i++) {
        size_t r = top + 3u + i;
        size_t match_idx = scroll + i;
        bool is_sel = (matched > 0 && match_idx == selected);
        mag_style lbg_st = is_sel ? row_sel : row_norm;

        mag_screen_put_cell(scr, r, left, 0x2502u, border);
        for (size_t c = 0; c < list_w; c++) {
            mag_screen_put_cell(scr, r, left + 1u + c, ' ', lbg_st);
        }
        if (has_preview) {
            mag_screen_put_cell(scr, r, div_col, 0x2502u, border);
            for (size_t c = 0; c < prev_w; c++) {
                mag_screen_put_cell(scr, r, prev_left + c, ' ', border);
            }
        }
        mag_screen_put_cell(scr, r, left + box_w - 1u, 0x2502u, border);

        if (matched == 0) {
            if (i == 0) {
                const char *empty_msg =
                    (mag_nav_picker_kind(ed) == MAG_PICKER_GREP && qlen == 0)
                        ? "Type to grep workspace (smart-case regex)..."
                        : "No matches";
                (void)mag_screen_put_str(scr, r, left + 3u,
                                         list_w > 3u ? list_w - 3u : 0u,
                                         empty_msg, dim_st);
            }
        } else if (match_idx < matched) {
            mag_picker_row prow;
            if (mag_nav_picker_get_row(ed, match_idx, &prow)) {
                size_t col = left + 1u;
                size_t col_end = left + 1u + list_w;

                if (col + 2u < col_end) {
                    if (is_sel) {
                        mag_screen_put_cell(scr, r, col, 0x25B8u, hl_sel);
                    } else {
                        mag_screen_put_cell(scr, r, col, ' ', row_norm);
                    }
                    col += 2u;
                }

                if (prow.prefix != NULL && prow.prefix_len > 0 &&
                    col < col_end) {
                    size_t max_pref = (col_end - col) / 2u;
                    if (max_pref < 16u && col_end - col > 16u) {
                        max_pref = 16u;
                    }
                    size_t poff = 0;
                    while (poff < prow.prefix_len && col < col_end &&
                           max_pref > 0) {
                        uint32_t cp = 0;
                        poff += picker_decode_utf8(prow.prefix, prow.prefix_len,
                                                   poff, &cp);
                        mag_screen_put_cell(scr, r, col++, cp,
                                            is_sel ? prefix_sel : prefix_norm);
                        max_pref--;
                    }
                    if (col < col_end) {
                        mag_screen_put_cell(scr, r, col++, ' ', lbg_st);
                    }
                }

                size_t toff = 0;
                while (prow.text != NULL && toff < prow.text_len &&
                       col < col_end) {
                    size_t cur_byte = toff;
                    uint32_t cp = 0;
                    toff +=
                        picker_decode_utf8(prow.text, prow.text_len, toff, &cp);

                    bool is_hl = false;
                    if (prow.hl_span_end > prow.hl_span_start) {
                        is_hl = (cur_byte >= prow.hl_span_start &&
                                 cur_byte < prow.hl_span_end);
                    } else if (prow.hl_count > 0) {
                        is_hl = picker_pos_highlighted(
                            prow.hl_pos, prow.hl_count, cur_byte);
                    } else if (prow.is_dirty && cur_byte < 3u) {
                        is_hl = true;
                    }

                    mag_style cst = is_hl ? (is_sel ? hl_sel : hl_norm) : lbg_st;
                    mag_screen_put_cell(scr, r, col++, cp, cst);
                }
            }
        }

        /* Render preview pane row. */
        if (has_preview && pv != NULL && prev_w > 2u) {
            if (i == 0) {
                (void)mag_screen_put_str(scr, r, prev_left + 1u, prev_w - 2u,
                                         pv->title, title_st);
            } else if (i - 1u < pv->line_count) {
                size_t pl_idx = i - 1u;
                size_t line_no = pv->first_line_1based + pl_idx;
                bool is_focus =
                    (pv->focus_line_1based > 0 &&
                     line_no == pv->focus_line_1based);

                if (is_focus) {
                    for (size_t c = 0; c < prev_w; c++) {
                        mag_screen_put_cell(scr, r, prev_left + c, ' ',
                                            prev_focus);
                    }
                }

                char lnum[16];
                snprintf(lnum, sizeof(lnum), "%4zu ", line_no);
                size_t ln_w = strlen(lnum);
                (void)mag_screen_put_str(scr, r, prev_left + 1u,
                                         prev_w > 2u ? prev_w - 2u : 0u, lnum,
                                         is_focus ? prev_focus_ln : dim_st);
                if (prev_w > ln_w + 2u) {
                    (void)mag_screen_put_str(scr, r, prev_left + 1u + ln_w,
                                             prev_w - ln_w - 2u,
                                             pv->lines[pl_idx],
                                             is_focus ? prev_focus : prev_text);
                }
            }
        }
    }

    /* Bottom border: ╰─ hints ───────────┴──────────╯ */
    mag_screen_put_cell(scr, bot, left, 0x2570u, border);
    for (size_t c = 1; c + 1 < box_w; c++) {
        uint32_t ch =
            (has_preview && left + c == div_col) ? 0x2534u : 0x2500u;
        mag_screen_put_cell(scr, bot, left + c, ch, border);
    }
    mag_screen_put_cell(scr, bot, left + box_w - 1u, 0x256Fu, border);

    char hint_buf[128];
    snprintf(hint_buf, sizeof(hint_buf), " %s ", mag_nav_picker_hint(ed));
    size_t max_hint = has_preview ? (list_w > 2u ? list_w - 2u : 0u)
                                  : (inner_w > 2u ? inner_w - 2u : 0u);
    if (max_hint > 0) {
        (void)mag_screen_put_str(scr, bot, left + 2u, max_hint, hint_buf,
                                 hint_st);
    }

    return true;
}

/* --------------------------------------------------------------------------
 * Public Renderer Entry Points
 * -------------------------------------------------------------------------- */

void mag_renderer_init(mag_renderer *r) {
    if (r == NULL) {
        return;
    }
    memset(r, 0, sizeof(*r));
    r->force_full = true;
}

void mag_renderer_invalidate(mag_renderer *r) {
    if (r != NULL) {
        r->force_full = true;
    }
}

void mag_renderer_draw(mag_renderer *r, const mag_editor *ed, mag_screen *scr) {
    if (r == NULL || ed == NULL || scr == NULL) {
        return;
    }

    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        mag_screen_clear(scr, style_text());
        return;
    }

    size_t status_row = scr->height >= 2 ? scr->height - 2 : 0;
    size_t cmd_row = scr->height >= 1 ? scr->height - 1 : 0;
    size_t viewport_h = scr->height > 2 ? scr->height - 2 : 0;

    size_t gutter_w = compute_gutter_width(ec_doc_line_count(buf->doc));
    size_t text_w = scr->width > gutter_w ? scr->width - gutter_w : 1;

    if (ec_view_width(buf->view) != text_w ||
        ec_view_height(buf->view) != (viewport_h > 0 ? viewport_h : 1)) {
        ec_view_resize(buf->view, text_w, viewport_h > 0 ? viewport_h : 1);
    }

    ec_cursor pcur = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
    ec_pos cur_pos;
    if (ec_doc_byte_to_pos(buf->doc, pcur.head, &cur_pos) != EC_OK) {
        cur_pos.line = 0;
        cur_pos.col = 0;
    }
    size_t cur_vcol = visual_col_for_byte(buf->doc, cur_pos.line, cur_pos.col);
    ec_pos vis_pos;
    vis_pos.line = cur_pos.line;
    vis_pos.col = cur_vcol;
    ec_view_ensure_visible(buf->view, vis_pos, 2, 4);

    size_t top_line = ec_view_top_line(buf->view);
    size_t left_col = ec_view_left_col(buf->view);
    ec_damage dmg = ec_view_take_damage(buf->view);

    bool need_full =
        r->force_full || dmg.full_redraw || (r->last_buf_id != buf->id) ||
        (r->last_top_line != top_line) || (r->last_left_col != left_col) ||
        (r->last_width != scr->width) || (r->last_height != scr->height) ||
        (r->last_gutter_width != gutter_w) || (r->last_mode != ed->mode) ||
        (ed->mode == MAG_MODE_SELECT) || (r->last_mode == MAG_MODE_SELECT) ||
        (r->last_sel_count != ec_sel_count(buf->sel)) ||
        (ec_sel_count(buf->sel) > 1) || r->last_had_which_key ||
        r->last_had_popup || ed->popup_visible || r->last_had_picker ||
        mag_nav_is_open(ed);

    r->last_rows_painted = 0;

    if (viewport_h > 0) {
        if (need_full) {
            for (size_t row = 0; row < viewport_h; row++) {
                render_viewport_row(ed, buf, scr, row, top_line + row, gutter_w,
                                    left_col, cur_pos.line);
                r->last_rows_painted++;
            }
        } else {
            /* Damage-driven partial redraw: only repaint touched lines. */
            if (dmg.dirty) {
                for (size_t row = 0; row < viewport_h; row++) {
                    size_t dl = top_line + row;
                    if (dl >= dmg.first_dirty_line &&
                        dl <= dmg.last_dirty_line) {
                        render_viewport_row(ed, buf, scr, row, dl, gutter_w,
                                            left_col, cur_pos.line);
                        r->last_rows_painted++;
                    }
                }
            }
            /* Repaint old & new active line numbers if cursor moved lines. */
            if (r->last_cursor_line != cur_pos.line) {
                size_t lines_to_refresh[2] = {r->last_cursor_line, cur_pos.line};
                for (int k = 0; k < 2; k++) {
                    size_t dl = lines_to_refresh[k];
                    if (dl >= top_line && dl < top_line + viewport_h) {
                        bool already_done =
                            dmg.dirty && dl >= dmg.first_dirty_line &&
                            dl <= dmg.last_dirty_line;
                        if (!already_done) {
                            render_viewport_row(ed, buf, scr, dl - top_line, dl,
                                                gutter_w, left_col,
                                                cur_pos.line);
                            r->last_rows_painted++;
                        }
                    }
                }
            }
        }
    }

    if (scr->height >= 2) {
        render_statusline(ed, buf, scr, status_row, cur_pos);
    }
    size_t cmd_cursor_col = render_command_bar(ed, scr, cmd_row);

    bool picker_visible = false;
    size_t picker_cur_row = 0;
    size_t picker_cur_col = 0;
    if (mag_nav_is_open(ed)) {
        picker_visible =
            render_picker_modal(ed, scr, &picker_cur_row, &picker_cur_col);
    }
    r->last_picker_visible = picker_visible;

    bool wk_visible = false;
    if (!picker_visible && ed->mode != MAG_MODE_INSERT &&
        ed->mode != MAG_MODE_COMMAND) {
        wk_visible = render_which_key_popup(ed, scr, viewport_h);
    }
    r->last_which_key_visible = wk_visible;

    bool popup_visible = false;
    if (!picker_visible && ed->popup_visible) {
        popup_visible = render_info_popup(ed, scr, viewport_h);
    }
    r->last_popup_visible = popup_visible;

    /* Cursor placement & mode-aware DECSCUSR shape. */
    if (picker_visible) {
        mag_screen_set_cursor(scr, picker_cur_row, picker_cur_col, true,
                              MAG_CURSOR_BAR);
    } else if (ed->mode == MAG_MODE_COMMAND) {
        mag_screen_set_cursor(scr, cmd_row, cmd_cursor_col, true,
                              MAG_CURSOR_BAR);
    } else if (viewport_h > 0 && cur_pos.line >= top_line &&
               cur_pos.line < top_line + viewport_h) {
        size_t srow = cur_pos.line - top_line;
        size_t scol = gutter_w + (cur_vcol >= left_col ? cur_vcol - left_col : 0);
        mag_cursor_shape shape = MAG_CURSOR_BLOCK;
        if (ed->mode == MAG_MODE_INSERT) {
            shape = MAG_CURSOR_BAR;
        } else if (ed->mode == MAG_MODE_SELECT) {
            shape = MAG_CURSOR_UNDERLINE;
        }
        mag_screen_set_cursor(scr, srow, scol, true, shape);
    } else {
        mag_screen_set_cursor(scr, 0, 0, false, MAG_CURSOR_BLOCK);
    }

    r->last_buf_id = buf->id;
    r->last_top_line = top_line;
    r->last_left_col = left_col;
    r->last_width = scr->width;
    r->last_height = scr->height;
    r->last_gutter_width = gutter_w;
    r->last_cursor_line = cur_pos.line;
    r->last_mode = ed->mode;
    r->last_sel_count = ec_sel_count(buf->sel);
    r->last_primary_anchor = pcur.anchor;
    r->last_primary_head = pcur.head;
    r->last_had_which_key = wk_visible;
    r->last_had_popup = popup_visible;
    r->last_had_picker = picker_visible;
    r->force_full = false;
}
