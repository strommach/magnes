#include "editor.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* --------------------------------------------------------------------------
 * Small utilities
 * -------------------------------------------------------------------------- */

static bool is_word_byte(unsigned char c) {
    return isalnum(c) || c == '_';
}

static bool is_blank_byte(unsigned char c) {
    return c == ' ' || c == '\t';
}

static unsigned char doc_byte_at(const ec_doc *doc, size_t offset) {
    char c = 0;
    if (ec_doc_copy(doc, offset, &c, 1) != 1) {
        return 0;
    }
    return (unsigned char)c;
}

static size_t effective_count(const mag_editor *ed) {
    return ed->count > 0 ? ed->count : 1;
}

static void reset_pending(mag_editor *ed) {
    ed->count = 0;
    ed->pending_op = MAG_OP_NONE;
    ed->char_wait = MAG_CHAR_WAIT_NONE;
    ed->pending_len = 0;
}

static void editor_set_reg(mag_editor *ed, const char *data, size_t len,
                           bool linewise) {
    free(ed->reg_data);
    ed->reg_data = NULL;
    ed->reg_len = 0;
    ed->reg_linewise = linewise;

    if (len == 0) {
        return;
    }
    ed->reg_data = (char *)malloc(len + 1);
    if (ed->reg_data == NULL) {
        return;
    }
    memcpy(ed->reg_data, data, len);
    ed->reg_data[len] = '\0';
    ed->reg_len = len;
}

static void editor_yank_range(mag_editor *ed, const ec_doc *doc, ec_range r,
                              bool linewise) {
    if (r.end <= r.start) {
        editor_set_reg(ed, "", 0, linewise);
        return;
    }
    size_t len = r.end - r.start;
    char *tmp = (char *)malloc(len);
    if (tmp == NULL) {
        return;
    }
    size_t got = ec_doc_copy(doc, r.start, tmp, len);
    editor_set_reg(ed, tmp, got, linewise);
    free(tmp);
}

static void editor_ensure_cursor_visible(mag_editor *ed) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t primary = ec_sel_primary_index(buf->sel);
    ec_cursor cur = ec_sel_get(buf->sel, primary);
    ec_pos pos;
    if (ec_doc_byte_to_pos(buf->doc, cur.head, &pos) == EC_OK) {
        ec_view_ensure_visible(buf->view, pos, 2, 4);
    }
}

static size_t clamp_normal_offset(const ec_doc *doc, size_t offset) {
    size_t total = ec_doc_byte_len(doc);
    if (total == 0) {
        return 0;
    }
    if (offset > total) {
        offset = total;
    }
    ec_pos pos;
    if (ec_doc_byte_to_pos(doc, offset, &pos) != EC_OK) {
        return 0;
    }
    ec_range lr;
    if (ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return 0;
    }
    if (lr.start == lr.end) {
        return lr.start;
    }
    if (offset >= lr.end) {
        return ec_doc_prev_char(doc, lr.end);
    }
    return ec_doc_align_char(doc, offset);
}

static void set_primary_cursor(mag_editor *ed, size_t offset, bool keep_anchor,
                               bool preserve_desired_col) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t primary = ec_sel_primary_index(buf->sel);
    ec_cursor cur = ec_sel_get(buf->sel, primary);
    size_t desired = cur.desired_col;

    size_t head = (ed->mode == MAG_MODE_INSERT)
                      ? ec_doc_align_char(buf->doc, offset)
                      : clamp_normal_offset(buf->doc, offset);
    size_t anchor = keep_anchor ? cur.anchor : head;

    (void)ec_sel_set_single(buf->sel, anchor, head);

    if (preserve_desired_col) {
        /* Preserve vertical column memory across shorter lines. */
        ec_pos pos;
        if (ec_doc_byte_to_pos(buf->doc, head, &pos) == EC_OK) {
            (void)desired;
        }
    }
    editor_ensure_cursor_visible(ed);
}

static void insert_tx_ensure(mag_editor *ed, ec_doc *doc) {
    if (!ed->insert_tx_open && !ec_doc_tx_active(doc)) {
        if (ec_doc_tx_begin(doc) == EC_OK) {
            ed->insert_tx_open = true;
        }
    }
}

static void insert_tx_finish(mag_editor *ed, ec_doc *doc) {
    if (ed->insert_tx_open) {
        if (ec_doc_tx_active(doc)) {
            (void)ec_doc_tx_commit(doc);
        }
        ed->insert_tx_open = false;
    }
}

/* --------------------------------------------------------------------------
 * Motions
 * -------------------------------------------------------------------------- */

static size_t motion_left(const ec_doc *doc, size_t off, size_t count) {
    ec_pos pos;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK) {
        return off;
    }
    ec_range lr;
    if (ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return off;
    }
    for (size_t i = 0; i < count && off > lr.start; i++) {
        off = ec_doc_prev_char(doc, off);
    }
    return off;
}

static size_t motion_right(const ec_doc *doc, size_t off, size_t count,
                           bool allow_eol) {
    ec_pos pos;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK) {
        return off;
    }
    ec_range lr;
    if (ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return off;
    }
    if (lr.start == lr.end) {
        return lr.start;
    }
    size_t limit = allow_eol ? lr.end : ec_doc_prev_char(doc, lr.end);
    for (size_t i = 0; i < count && off < limit; i++) {
        size_t next = ec_doc_next_char(doc, off);
        if (next > limit) {
            break;
        }
        off = next;
    }
    return off;
}

static size_t motion_vertical(const ec_doc *doc, size_t off, int dir,
                              size_t count) {
    ec_pos pos;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK) {
        return off;
    }
    size_t lines = ec_doc_line_count(doc);
    size_t target_line = pos.line;
    if (dir > 0) {
        target_line = (pos.line + count < lines) ? pos.line + count : lines - 1;
    } else {
        target_line = (pos.line > count) ? pos.line - count : 0;
    }
    ec_pos next_pos;
    next_pos.line = target_line;
    next_pos.col = pos.col;
    size_t out_off = off;
    if (ec_doc_pos_to_byte(doc, next_pos, &out_off) != EC_OK) {
        return off;
    }
    return clamp_normal_offset(doc, out_off);
}

static size_t motion_line_start(const ec_doc *doc, size_t off) {
    ec_pos pos;
    ec_range lr;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK ||
        ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return off;
    }
    return lr.start;
}

static size_t motion_first_nonblank(const ec_doc *doc, size_t off) {
    ec_pos pos;
    ec_range lr;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK ||
        ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return off;
    }
    size_t cur = lr.start;
    while (cur < lr.end && is_blank_byte(doc_byte_at(doc, cur))) {
        cur++;
    }
    if (cur == lr.end && lr.end > lr.start) {
        return ec_doc_prev_char(doc, lr.end);
    }
    return cur;
}

static size_t motion_line_end(const ec_doc *doc, size_t off, bool inclusive) {
    ec_pos pos;
    ec_range lr;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK ||
        ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return off;
    }
    if (inclusive) {
        return lr.end;
    }
    if (lr.end > lr.start) {
        return ec_doc_prev_char(doc, lr.end);
    }
    return lr.start;
}

static int char_class(unsigned char c) {
    if (c == '\n' || c == '\r' || is_blank_byte(c)) {
        return 0;
    }
    if (is_word_byte(c)) {
        return 1;
    }
    return 2;
}

static size_t motion_word_next(const ec_doc *doc, size_t off, size_t count) {
    size_t total = ec_doc_byte_len(doc);
    for (size_t step = 0; step < count && off < total; step++) {
        int cls = char_class(doc_byte_at(doc, off));
        if (cls != 0) {
            while (off < total && char_class(doc_byte_at(doc, off)) == cls) {
                off = ec_doc_next_char(doc, off);
            }
        }
        while (off < total && char_class(doc_byte_at(doc, off)) == 0) {
            off = ec_doc_next_char(doc, off);
        }
    }
    return off;
}

static size_t motion_word_prev(const ec_doc *doc, size_t off, size_t count) {
    for (size_t step = 0; step < count && off > 0; step++) {
        off = ec_doc_prev_char(doc, off);
        while (off > 0 && char_class(doc_byte_at(doc, off)) == 0) {
            off = ec_doc_prev_char(doc, off);
        }
        int cls = char_class(doc_byte_at(doc, off));
        while (off > 0) {
            size_t prev = ec_doc_prev_char(doc, off);
            if (char_class(doc_byte_at(doc, prev)) != cls) {
                break;
            }
            off = prev;
        }
    }
    return off;
}

static size_t motion_word_end(const ec_doc *doc, size_t off, size_t count) {
    size_t total = ec_doc_byte_len(doc);
    if (total == 0) {
        return 0;
    }
    for (size_t step = 0; step < count; step++) {
        size_t next = ec_doc_next_char(doc, off);
        if (next >= total) {
            break;
        }
        off = next;
        while (off < total && char_class(doc_byte_at(doc, off)) == 0) {
            size_t n = ec_doc_next_char(doc, off);
            if (n == off) {
                break;
            }
            off = n;
        }
        if (off >= total) {
            return ec_doc_prev_char(doc, total);
        }
        int cls = char_class(doc_byte_at(doc, off));
        for (;;) {
            size_t n = ec_doc_next_char(doc, off);
            if (n >= total || char_class(doc_byte_at(doc, n)) != cls) {
                break;
            }
            off = n;
        }
    }
    return off;
}

static bool is_ws_byte(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static size_t motion_bigword_next(const ec_doc *doc, size_t off, size_t count) {
    size_t total = ec_doc_byte_len(doc);
    for (size_t step = 0; step < count && off < total; step++) {
        while (off < total && !is_ws_byte(doc_byte_at(doc, off))) {
            off = ec_doc_next_char(doc, off);
        }
        while (off < total && is_ws_byte(doc_byte_at(doc, off))) {
            off = ec_doc_next_char(doc, off);
        }
    }
    return off;
}

static size_t motion_bigword_prev(const ec_doc *doc, size_t off, size_t count) {
    for (size_t step = 0; step < count && off > 0; step++) {
        off = ec_doc_prev_char(doc, off);
        while (off > 0 && is_ws_byte(doc_byte_at(doc, off))) {
            off = ec_doc_prev_char(doc, off);
        }
        while (off > 0) {
            size_t prev = ec_doc_prev_char(doc, off);
            if (is_ws_byte(doc_byte_at(doc, prev))) {
                break;
            }
            off = prev;
        }
    }
    return off;
}

static size_t motion_bigword_end(const ec_doc *doc, size_t off, size_t count) {
    size_t total = ec_doc_byte_len(doc);
    if (total == 0) {
        return 0;
    }
    for (size_t step = 0; step < count; step++) {
        size_t next = ec_doc_next_char(doc, off);
        if (next >= total) {
            break;
        }
        off = next;
        while (off < total && is_ws_byte(doc_byte_at(doc, off))) {
            size_t n = ec_doc_next_char(doc, off);
            if (n == off) {
                break;
            }
            off = n;
        }
        if (off >= total) {
            return ec_doc_prev_char(doc, total);
        }
        for (;;) {
            size_t n = ec_doc_next_char(doc, off);
            if (n >= total || is_ws_byte(doc_byte_at(doc, n))) {
                break;
            }
            off = n;
        }
    }
    return off;
}

static bool line_is_blank(const ec_doc *doc, size_t line) {
    ec_range lr;
    if (ec_doc_line_range(doc, line, false, &lr) != EC_OK) {
        return true;
    }
    for (size_t p = lr.start; p < lr.end; p++) {
        if (!is_blank_byte(doc_byte_at(doc, p))) {
            return false;
        }
    }
    return true;
}

static size_t motion_paragraph(const ec_doc *doc, size_t off, int dir,
                               size_t count) {
    ec_pos pos;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK) {
        return off;
    }
    size_t lines = ec_doc_line_count(doc);
    size_t cur = pos.line;

    for (size_t step = 0; step < count; step++) {
        if (dir > 0) {
            while (cur + 1 < lines && line_is_blank(doc, cur)) {
                cur++;
            }
            while (cur + 1 < lines && !line_is_blank(doc, cur)) {
                cur++;
            }
        } else {
            if (cur > 0) {
                cur--;
            }
            while (cur > 0 && line_is_blank(doc, cur)) {
                cur--;
            }
            while (cur > 0 && !line_is_blank(doc, cur)) {
                cur--;
            }
        }
    }

    ec_range lr;
    if (ec_doc_line_range(doc, cur, false, &lr) != EC_OK) {
        return off;
    }
    return lr.start;
}

static bool bracket_pair(unsigned char c, unsigned char *out_match,
                         bool *out_forward) {
    switch (c) {
    case '(':
        *out_match = ')';
        *out_forward = true;
        return true;
    case ')':
        *out_match = '(';
        *out_forward = false;
        return true;
    case '[':
        *out_match = ']';
        *out_forward = true;
        return true;
    case ']':
        *out_match = '[';
        *out_forward = false;
        return true;
    case '{':
        *out_match = '}';
        *out_forward = true;
        return true;
    case '}':
        *out_match = '{';
        *out_forward = false;
        return true;
    case '<':
        *out_match = '>';
        *out_forward = true;
        return true;
    case '>':
        *out_match = '<';
        *out_forward = false;
        return true;
    default:
        return false;
    }
}

static bool motion_match_bracket(const ec_doc *doc, size_t off,
                                 size_t *out_off) {
    size_t total = ec_doc_byte_len(doc);
    if (total == 0) {
        return false;
    }

    unsigned char ch = doc_byte_at(doc, off);
    unsigned char match = 0;
    bool forward = true;
    size_t start = off;

    if (!bracket_pair(ch, &match, &forward)) {
        /* Vim behavior: scan forward on current line for first delimiter. */
        ec_pos pos;
        ec_range lr;
        if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK ||
            ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
            return false;
        }
        bool found = false;
        for (size_t p = off; p < lr.end; p++) {
            unsigned char c = doc_byte_at(doc, p);
            if (bracket_pair(c, &match, &forward)) {
                ch = c;
                start = p;
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }

    int depth = 0;
    if (forward) {
        for (size_t p = start; p < total; p++) {
            unsigned char c = doc_byte_at(doc, p);
            if (c == ch) {
                depth++;
            } else if (c == match) {
                depth--;
                if (depth == 0) {
                    *out_off = p;
                    return true;
                }
            }
        }
    } else {
        size_t p = start + 1;
        while (p > 0) {
            p--;
            unsigned char c = doc_byte_at(doc, p);
            if (c == ch) {
                depth++;
            } else if (c == match) {
                depth--;
                if (depth == 0) {
                    *out_off = p;
                    return true;
                }
            }
        }
    }
    return false;
}

/* --------------------------------------------------------------------------
 * Intuitive Text Objects (iw/aw, iW/aW, ip/ap, pairs, quotes)
 * -------------------------------------------------------------------------- */

static bool is_textobj_action(mag_action act) {
    return act >= MAG_ACT_OBJ_INNER_WORD && act <= MAG_ACT_OBJ_AROUND_BQUOTE;
}

static bool textobj_word_range(const ec_doc *doc, size_t off, bool bigword,
                               bool around, ec_range *out) {
    size_t total = ec_doc_byte_len(doc);
    if (total == 0 || off >= total) {
        return false;
    }

    size_t s = off;
    size_t e = off;
    if (bigword) {
        bool ws = is_ws_byte(doc_byte_at(doc, off));
        while (s > 0 && is_ws_byte(doc_byte_at(doc, s - 1)) == ws) {
            s--;
        }
        while (e < total && is_ws_byte(doc_byte_at(doc, e)) == ws) {
            e++;
        }
    } else {
        int cls = char_class(doc_byte_at(doc, off));
        while (s > 0 && char_class(doc_byte_at(doc, s - 1)) == cls) {
            s--;
        }
        while (e < total && char_class(doc_byte_at(doc, e)) == cls) {
            e++;
        }
    }

    if (around) {
        size_t e2 = e;
        while (e2 < total && is_blank_byte(doc_byte_at(doc, e2))) {
            e2++;
        }
        if (e2 > e) {
            e = e2;
        } else {
            while (s > 0 && is_blank_byte(doc_byte_at(doc, s - 1))) {
                s--;
            }
        }
    }

    out->start = s;
    out->end = e;
    return e > s;
}

static bool textobj_para_range(const ec_doc *doc, size_t off, bool around,
                               ec_range *out) {
    ec_pos pos;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK) {
        return false;
    }
    size_t lines = ec_doc_line_count(doc);
    bool blank = line_is_blank(doc, pos.line);
    size_t first = pos.line;
    size_t last = pos.line;

    while (first > 0 && line_is_blank(doc, first - 1) == blank) {
        first--;
    }
    while (last + 1 < lines && line_is_blank(doc, last + 1) == blank) {
        last++;
    }

    if (around && !blank) {
        size_t after = last;
        while (after + 1 < lines && line_is_blank(doc, after + 1)) {
            after++;
        }
        if (after > last) {
            last = after;
        } else {
            while (first > 0 && line_is_blank(doc, first - 1)) {
                first--;
            }
        }
    }

    ec_range lr_first;
    ec_range lr_last;
    if (ec_doc_line_range(doc, first, true, &lr_first) != EC_OK ||
        ec_doc_line_range(doc, last, true, &lr_last) != EC_OK) {
        return false;
    }
    out->start = lr_first.start;
    out->end = lr_last.end;
    return out->end >= out->start;
}

static bool textobj_pair_range(const ec_doc *doc, size_t off,
                               unsigned char open_ch, unsigned char close_ch,
                               bool around, ec_range *out) {
    size_t total = ec_doc_byte_len(doc);
    if (total == 0) {
        return false;
    }
    if (off >= total) {
        off = total - 1;
    }

    /* Find enclosing opening delimiter scanning backward with nesting depth. */
    size_t open_pos = 0;
    bool found_open = false;
    int depth = 0;

    if (doc_byte_at(doc, off) == open_ch) {
        open_pos = off;
        found_open = true;
    } else {
        size_t p = off;
        if (doc_byte_at(doc, p) == close_ch && p > 0) {
            p--;
        }
        for (;;) {
            unsigned char c = doc_byte_at(doc, p);
            if (c == close_ch && p != off) {
                depth++;
            } else if (c == open_ch) {
                if (depth == 0) {
                    open_pos = p;
                    found_open = true;
                    break;
                }
                depth--;
            }
            if (p == 0) {
                break;
            }
            p--;
        }
    }

    /* If not inside a pair, look forward on the current line for the next one! */
    if (!found_open) {
        ec_pos pos;
        ec_range lr;
        if (ec_doc_byte_to_pos(doc, off, &pos) == EC_OK &&
            ec_doc_line_range(doc, pos.line, false, &lr) == EC_OK) {
            for (size_t p = off; p < lr.end; p++) {
                if (doc_byte_at(doc, p) == open_ch) {
                    open_pos = p;
                    found_open = true;
                    break;
                }
            }
        }
    }
    if (!found_open) {
        return false;
    }

    /* Scan forward from open_pos to find matching close_ch. */
    depth = 0;
    for (size_t p = open_pos; p < total; p++) {
        unsigned char c = doc_byte_at(doc, p);
        if (c == open_ch) {
            depth++;
        } else if (c == close_ch) {
            depth--;
            if (depth == 0) {
                out->start = around ? open_pos : open_pos + 1;
                out->end = around ? p + 1 : p;
                return true;
            }
        }
    }
    return false;
}

static bool textobj_quote_range(const ec_doc *doc, size_t off, unsigned char q,
                                bool around, ec_range *out) {
    ec_pos pos;
    ec_range lr;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK ||
        ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return false;
    }

    /* Collect unescaped quote positions on the current line. */
    size_t quotes[128];
    size_t qcount = 0;
    for (size_t p = lr.start; p < lr.end && qcount < 128; p++) {
        unsigned char c = doc_byte_at(doc, p);
        if (c == '\\' && p + 1 < lr.end) {
            p++;
            continue;
        }
        if (c == q) {
            quotes[qcount++] = p;
        }
    }
    if (qcount < 2) {
        return false;
    }

    /* Prefer the pair containing cursor; otherwise first pair ahead on line. */
    for (size_t i = 0; i + 1 < qcount; i += 2) {
        size_t s = quotes[i];
        size_t e = quotes[i + 1];
        if ((off >= s && off <= e) || s >= off) {
            out->start = around ? s : s + 1;
            out->end = around ? e + 1 : e;
            return true;
        }
    }
    return false;
}

static bool compute_textobj_range(const ec_doc *doc, size_t off, mag_action act,
                                  ec_range *out, bool *out_linewise) {
    *out_linewise = false;
    switch (act) {
    case MAG_ACT_OBJ_INNER_WORD:
        return textobj_word_range(doc, off, false, false, out);
    case MAG_ACT_OBJ_AROUND_WORD:
        return textobj_word_range(doc, off, false, true, out);
    case MAG_ACT_OBJ_INNER_BIGWORD:
        return textobj_word_range(doc, off, true, false, out);
    case MAG_ACT_OBJ_AROUND_BIGWORD:
        return textobj_word_range(doc, off, true, true, out);
    case MAG_ACT_OBJ_INNER_PARA:
        *out_linewise = true;
        return textobj_para_range(doc, off, false, out);
    case MAG_ACT_OBJ_AROUND_PARA:
        *out_linewise = true;
        return textobj_para_range(doc, off, true, out);
    case MAG_ACT_OBJ_INNER_PAREN:
        return textobj_pair_range(doc, off, '(', ')', false, out);
    case MAG_ACT_OBJ_AROUND_PAREN:
        return textobj_pair_range(doc, off, '(', ')', true, out);
    case MAG_ACT_OBJ_INNER_BRACKET:
        return textobj_pair_range(doc, off, '[', ']', false, out);
    case MAG_ACT_OBJ_AROUND_BRACKET:
        return textobj_pair_range(doc, off, '[', ']', true, out);
    case MAG_ACT_OBJ_INNER_BRACE:
        return textobj_pair_range(doc, off, '{', '}', false, out);
    case MAG_ACT_OBJ_AROUND_BRACE:
        return textobj_pair_range(doc, off, '{', '}', true, out);
    case MAG_ACT_OBJ_INNER_ANGLE:
        return textobj_pair_range(doc, off, '<', '>', false, out);
    case MAG_ACT_OBJ_AROUND_ANGLE:
        return textobj_pair_range(doc, off, '<', '>', true, out);
    case MAG_ACT_OBJ_INNER_DQUOTE:
        return textobj_quote_range(doc, off, '"', false, out);
    case MAG_ACT_OBJ_AROUND_DQUOTE:
        return textobj_quote_range(doc, off, '"', true, out);
    case MAG_ACT_OBJ_INNER_SQUOTE:
        return textobj_quote_range(doc, off, '\'', false, out);
    case MAG_ACT_OBJ_AROUND_SQUOTE:
        return textobj_quote_range(doc, off, '\'', true, out);
    case MAG_ACT_OBJ_INNER_BQUOTE:
        return textobj_quote_range(doc, off, '`', false, out);
    case MAG_ACT_OBJ_AROUND_BQUOTE:
        return textobj_quote_range(doc, off, '`', true, out);
    default:
        return false;
    }
}

static bool motion_find_char(const ec_doc *doc, size_t off, mag_char_wait kind,
                             uint32_t target_cp, size_t count,
                             size_t *out_off) {
    ec_pos pos;
    ec_range lr;
    if (ec_doc_byte_to_pos(doc, off, &pos) != EC_OK ||
        ec_doc_line_range(doc, pos.line, false, &lr) != EC_OK) {
        return false;
    }

    size_t line_len = lr.end - lr.start;
    if (line_len == 0) {
        return false;
    }

    char *line = (char *)malloc(line_len);
    if (line == NULL) {
        return false;
    }
    (void)ec_doc_copy(doc, lr.start, line, line_len);

    size_t rel = off >= lr.start ? off - lr.start : 0;
    bool forward = (kind == MAG_CHAR_WAIT_FIND_FWD ||
                    kind == MAG_CHAR_WAIT_TILL_FWD);
    bool till = (kind == MAG_CHAR_WAIT_TILL_FWD ||
                 kind == MAG_CHAR_WAIT_TILL_BWD);

    size_t found_rel = rel;
    size_t hits = 0;

    if (forward) {
        size_t p = ec_utf8_next_boundary(line, line_len, rel);
        while (p < line_len) {
            uint32_t cp = 0;
            size_t step = ec_utf8_decode(line + p, line_len - p, &cp);
            if (cp == target_cp) {
                hits++;
                if (hits == count) {
                    found_rel = till ? ec_utf8_prev_boundary(line, p) : p;
                    free(line);
                    *out_off = lr.start + found_rel;
                    return true;
                }
            }
            p += step > 0 ? step : 1;
        }
    } else {
        size_t p = rel;
        while (p > 0) {
            p = ec_utf8_prev_boundary(line, p);
            uint32_t cp = 0;
            (void)ec_utf8_decode(line + p, line_len - p, &cp);
            if (cp == target_cp) {
                hits++;
                if (hits == count) {
                    found_rel =
                        till ? ec_utf8_next_boundary(line, line_len, p) : p;
                    free(line);
                    *out_off = lr.start + found_rel;
                    return true;
                }
            }
        }
    }

    free(line);
    return false;
}

/* --------------------------------------------------------------------------
 * Operators & Selection Editing
 * -------------------------------------------------------------------------- */

static ec_range selection_byte_range(const ec_doc *doc, ec_cursor c,
                                     bool linewise) {
    ec_range r = ec_cursor_range(c);
    if (linewise) {
        ec_pos p_start;
        ec_pos p_end;
        ec_range lr_start;
        ec_range lr_end;
        if (ec_doc_byte_to_pos(doc, r.start, &p_start) == EC_OK &&
            ec_doc_byte_to_pos(doc, r.end, &p_end) == EC_OK &&
            ec_doc_line_range(doc, p_start.line, true, &lr_start) == EC_OK &&
            ec_doc_line_range(doc, p_end.line, true, &lr_end) == EC_OK) {
            ec_range out;
            out.start = lr_start.start;
            out.end = lr_end.end;
            return out;
        }
    }
    size_t total = ec_doc_byte_len(doc);
    if (r.end < total) {
        /* Inclusive selection covers the character under the end cursor. */
        r.end = ec_doc_next_char(doc, r.end);
    }
    return r;
}

static void sel_set_all_cursors(ec_sel_set *sel, const ec_cursor *cursors,
                                size_t cnt, size_t primary_idx) {
    if (sel == NULL || cursors == NULL || cnt == 0) {
        return;
    }
    ec_cursor want = cursors[primary_idx < cnt ? primary_idx : 0];
    (void)ec_sel_set_single(sel, cursors[0].anchor, cursors[0].head);
    for (size_t i = 1; i < cnt; i++) {
        (void)ec_sel_add(sel, cursors[i].anchor, cursors[i].head);
    }
    size_t fcnt = ec_sel_count(sel);
    for (size_t i = 0; i < fcnt; i++) {
        ec_cursor c = ec_sel_get(sel, i);
        if (c.head == want.head && c.anchor == want.anchor) {
            (void)ec_sel_set_primary(sel, i);
            return;
        }
    }
    for (size_t i = 0; i < fcnt; i++) {
        if (ec_sel_get(sel, i).head == want.head) {
            (void)ec_sel_set_primary(sel, i);
            return;
        }
    }
    if (primary_idx < fcnt) {
        (void)ec_sel_set_primary(sel, primary_idx);
    }
}

static void sel_collapse_anchors_keep_all(mag_buffer *buf) {
    if (buf == NULL) {
        return;
    }
    size_t cnt = ec_sel_count(buf->sel);
    if (cnt == 0) {
        return;
    }
    size_t old_primary = ec_sel_primary_index(buf->sel);
    ec_cursor *collapsed = (ec_cursor *)calloc(cnt, sizeof(*collapsed));
    if (collapsed == NULL) {
        return;
    }
    for (size_t i = 0; i < cnt; i++) {
        size_t h = clamp_normal_offset(buf->doc, ec_sel_get(buf->sel, i).head);
        collapsed[i].anchor = h;
        collapsed[i].head = h;
    }
    sel_set_all_cursors(buf->sel, collapsed, cnt, old_primary);
    free(collapsed);
}

static int range_cmp_asc(const void *a, const void *b) {
    const ec_range *ra = (const ec_range *)a;
    const ec_range *rb = (const ec_range *)b;
    if (ra->start < rb->start) {
        return -1;
    }
    if (ra->start > rb->start) {
        return 1;
    }
    if (ra->end < rb->end) {
        return -1;
    }
    if (ra->end > rb->end) {
        return 1;
    }
    return 0;
}

static void apply_operator_ranges(mag_editor *ed, mag_operator op,
                                  const ec_range *in_ranges, size_t range_cnt,
                                  size_t primary_idx, bool linewise) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL || in_ranges == NULL || range_cnt == 0) {
        return;
    }

    size_t p_idx = primary_idx < range_cnt ? primary_idx : 0;
    ec_range pr = in_ranges[p_idx];
    if (pr.end < pr.start) {
        size_t tmp = pr.start;
        pr.start = pr.end;
        pr.end = tmp;
    }
    editor_yank_range(ed, buf->doc, pr, linewise);

    if (op == MAG_OP_YANK) {
        if (ed->mode == MAG_MODE_SELECT) {
            ed->mode = MAG_MODE_NORMAL;
            ed->select_linewise = false;
            sel_collapse_anchors_keep_all(buf);
        }
        if (range_cnt > 1) {
            mag_editor_set_status(ed, false, "yanked %zu selections", range_cnt);
        } else {
            mag_editor_set_status(ed, false, "yanked %zu bytes",
                                  pr.end - pr.start);
        }
        return;
    }

    /* Normalize, sort, and merge any overlapping ranges. */
    ec_range *norm = (ec_range *)calloc(range_cnt, sizeof(*norm));
    if (norm == NULL) {
        return;
    }
    for (size_t i = 0; i < range_cnt; i++) {
        norm[i] = in_ranges[i];
        if (norm[i].end < norm[i].start) {
            size_t tmp = norm[i].start;
            norm[i].start = norm[i].end;
            norm[i].end = tmp;
        }
    }
    qsort(norm, range_cnt, sizeof(*norm), range_cmp_asc);

    size_t mcnt = 0;
    size_t primary_merged = 0;
    for (size_t i = 0; i < range_cnt; i++) {
        if (mcnt == 0 || norm[i].start > norm[mcnt - 1].end) {
            norm[mcnt] = norm[i];
            if (pr.start >= norm[mcnt].start && pr.start <= norm[mcnt].end) {
                primary_merged = mcnt;
            }
            mcnt++;
        } else {
            if (norm[i].end > norm[mcnt - 1].end) {
                norm[mcnt - 1].end = norm[i].end;
            }
            if (pr.start >= norm[mcnt - 1].start &&
                pr.start <= norm[mcnt - 1].end) {
                primary_merged = mcnt - 1;
            }
        }
    }

    /* Compute exact deletion lengths & post-edit cursor start offsets. */
    size_t *del_lens = (size_t *)calloc(mcnt, sizeof(*del_lens));
    ec_cursor *new_curs = (ec_cursor *)calloc(mcnt, sizeof(*new_curs));
    if (del_lens == NULL || new_curs == NULL) {
        free(del_lens);
        free(new_curs);
        free(norm);
        return;
    }

    size_t cumulative_del = 0;
    for (size_t i = 0; i < mcnt; i++) {
        size_t len = norm[i].end - norm[i].start;
        if (len > 0 && op == MAG_OP_CHANGE && linewise &&
            doc_byte_at(buf->doc, norm[i].end - 1) == '\n') {
            len--;
        }
        del_lens[i] = len;
        size_t post_pos = norm[i].start - cumulative_del;
        new_curs[i].anchor = post_pos;
        new_curs[i].head = post_pos;
        cumulative_del += len;
    }

    /* Delete back-to-front inside a single atomic transaction (1 undo). */
    bool tx_started = (mcnt > 1) && !ec_doc_tx_active(buf->doc) &&
                      (ec_doc_tx_begin(buf->doc) == EC_OK);
    for (size_t i = mcnt; i > 0; i--) {
        size_t idx = i - 1;
        if (del_lens[idx] > 0) {
            (void)ec_doc_delete(buf->doc, norm[idx].start, del_lens[idx]);
        }
    }
    if (tx_started) {
        (void)ec_doc_tx_commit(buf->doc);
    }

    if (op == MAG_OP_CHANGE) {
        ed->mode = MAG_MODE_INSERT;
    } else {
        ed->mode = MAG_MODE_NORMAL;
        for (size_t i = 0; i < mcnt; i++) {
            size_t clamped = clamp_normal_offset(buf->doc, new_curs[i].head);
            new_curs[i].anchor = clamped;
            new_curs[i].head = clamped;
        }
    }
    ed->select_linewise = false;
    sel_set_all_cursors(buf->sel, new_curs, mcnt, primary_merged);

    free(del_lens);
    free(new_curs);
    free(norm);
    editor_ensure_cursor_visible(ed);
}

static void apply_operator_on_lines(mag_editor *ed, mag_operator op,
                                    size_t count) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t sel_cnt = ec_sel_count(buf->sel);
    size_t primary = ec_sel_primary_index(buf->sel);
    size_t total_lines = ec_doc_line_count(buf->doc);
    size_t doc_len = ec_doc_byte_len(buf->doc);

    ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
    if (ranges == NULL) {
        return;
    }
    size_t valid = 0;
    size_t p_out = 0;
    for (size_t i = 0; i < sel_cnt; i++) {
        ec_cursor cur = ec_sel_get(buf->sel, i);
        ec_pos pos;
        if (ec_doc_byte_to_pos(buf->doc, cur.head, &pos) != EC_OK) {
            continue;
        }
        size_t last_line = (pos.line + count - 1 < total_lines)
                               ? pos.line + count - 1
                               : total_lines - 1;
        ec_range first_lr;
        ec_range last_lr;
        if (ec_doc_line_range(buf->doc, pos.line, true, &first_lr) != EC_OK ||
            ec_doc_line_range(buf->doc, last_line, true, &last_lr) != EC_OK) {
            continue;
        }
        ec_range span;
        span.start = first_lr.start;
        span.end = last_lr.end;
        if (op == MAG_OP_DELETE && span.start > 0 && span.end == doc_len &&
            doc_byte_at(buf->doc, span.end - 1) != '\n' &&
            doc_byte_at(buf->doc, span.start - 1) == '\n') {
            span.start--;
        }
        if (i == primary) {
            p_out = valid;
        }
        ranges[valid++] = span;
    }

    if (valid > 0) {
        apply_operator_ranges(ed, op, ranges, valid, p_out, true);
    }
    free(ranges);
}

static void apply_operator_on_selection(mag_editor *ed, mag_operator op) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t sel_cnt = ec_sel_count(buf->sel);
    size_t primary = ec_sel_primary_index(buf->sel);
    ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
    if (ranges == NULL) {
        return;
    }
    for (size_t i = 0; i < sel_cnt; i++) {
        ranges[i] = selection_byte_range(buf->doc, ec_sel_get(buf->sel, i),
                                         ed->select_linewise);
    }
    apply_operator_ranges(ed, op, ranges, sel_cnt, primary,
                          ed->select_linewise);
    free(ranges);
}

/* --------------------------------------------------------------------------
 * Search & Multi-Cursor Helpers
 * -------------------------------------------------------------------------- */

static void update_search_marks(mag_editor *ed, const char *query) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SEARCH);
    if (query == NULL || query[0] == '\0') {
        return;
    }
    size_t qlen = strlen(query);
    size_t pos = 0;
    size_t match = 0;
    size_t cap = 4096;
    while (cap-- > 0 &&
           ec_doc_find(buf->doc, pos, query, qlen, &match) == EC_OK) {
        ec_extmark m;
        memset(&m, 0, sizeof(m));
        m.start = match;
        m.end = match + qlen;
        m.ns = MAG_MARK_NS_SEARCH;
        m.tag = 1;
        m.start_gravity = EC_GRAVITY_LEFT;
        m.end_gravity = EC_GRAVITY_RIGHT;
        (void)ec_marks_add(buf->marks, m, NULL);
        pos = match + qlen;
    }
}

static void search_jump(mag_editor *ed, bool forward, bool from_cursor) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL || ed->search_query == NULL ||
        ed->search_query[0] == '\0') {
        mag_editor_set_status(ed, true, "no active search pattern");
        return;
    }

    size_t qlen = strlen(ed->search_query);
    size_t head = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;
    size_t match = 0;

    if (forward) {
        size_t start = from_cursor ? head : ec_doc_next_char(buf->doc, head);
        if (ec_doc_find(buf->doc, start, ed->search_query, qlen, &match) !=
            EC_OK) {
            if (ec_doc_find(buf->doc, 0, ed->search_query, qlen, &match) !=
                EC_OK) {
                mag_editor_set_status(ed, true, "pattern not found: %s",
                                      ed->search_query);
                return;
            }
            mag_editor_set_status(ed, false, "search wrapped to top");
        }
        set_primary_cursor(ed, match, false, false);
        return;
    }

    /* Backward search: find the last match strictly before head (or wrap). */
    size_t pos = 0;
    bool has_prev = false;
    size_t prev_match = 0;
    bool has_last = false;
    size_t last_match = 0;

    while (ec_doc_find(buf->doc, pos, ed->search_query, qlen, &match) ==
           EC_OK) {
        has_last = true;
        last_match = match;
        if (match < head) {
            has_prev = true;
            prev_match = match;
        }
        pos = match + 1;
    }

    if (has_prev) {
        set_primary_cursor(ed, prev_match, false, false);
    } else if (has_last) {
        set_primary_cursor(ed, last_match, false, false);
        mag_editor_set_status(ed, false, "search wrapped to bottom");
    } else {
        mag_editor_set_status(ed, true, "pattern not found: %s",
                              ed->search_query);
    }
}

static void multi_cursor_add_next(mag_editor *ed) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }

    size_t total = ec_doc_byte_len(buf->doc);
    if (total == 0) {
        return;
    }

    if (ed->mode != MAG_MODE_SELECT) {
        /* Select the word under the cursor first. */
        size_t head = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;
        if (head >= total || !is_word_byte(doc_byte_at(buf->doc, head))) {
            return;
        }
        size_t ws = head;
        while (ws > 0 && is_word_byte(doc_byte_at(buf->doc, ws - 1))) {
            ws--;
        }
        size_t we = head;
        while (we + 1 < total && is_word_byte(doc_byte_at(buf->doc, we + 1))) {
            we++;
        }
        (void)ec_sel_set_single(buf->sel, ws, we);
        ed->mode = MAG_MODE_SELECT;
        ed->select_linewise = false;
        editor_ensure_cursor_visible(ed);
        return;
    }

    /* Find next occurrence of the primary selection after the last cursor. */
    size_t cnt = ec_sel_count(buf->sel);
    ec_cursor pcur = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
    ec_range pr = selection_byte_range(buf->doc, pcur, false);
    if (pr.end <= pr.start) {
        return;
    }

    size_t needle_len = pr.end - pr.start;
    char *needle = (char *)malloc(needle_len);
    if (needle == NULL) {
        return;
    }
    (void)ec_doc_copy(buf->doc, pr.start, needle, needle_len);

    ec_range last_r =
        selection_byte_range(buf->doc, ec_sel_get(buf->sel, cnt - 1), false);
    size_t match = 0;
    if (ec_doc_find(buf->doc, last_r.end, needle, needle_len, &match) ==
        EC_OK) {
        size_t end_inclusive =
            ec_doc_prev_char(buf->doc, match + needle_len);
        (void)ec_sel_add(buf->sel, match, end_inclusive);
        mag_editor_set_status(ed, false, "%zu cursors", ec_sel_count(buf->sel));
    } else {
        mag_editor_set_status(ed, false, "no more matches (%zu cursors)", cnt);
    }
    free(needle);
}

/* --------------------------------------------------------------------------
 * First-Class Multi-Cursor Helpers (spawn, cycle, prune, multi-edit)
 * -------------------------------------------------------------------------- */

#define MAG_MC_MAX_CURSORS 512u

static void sel_rebuild_without(ec_sel_set *sel, size_t drop_idx) {
    size_t cnt = ec_sel_count(sel);
    if (cnt <= 1 || drop_idx >= cnt) {
        return;
    }
    size_t old_primary = ec_sel_primary_index(sel);
    ec_cursor *saved = (ec_cursor *)calloc(cnt, sizeof(*saved));
    if (saved == NULL) {
        return;
    }
    for (size_t i = 0; i < cnt; i++) {
        saved[i] = ec_sel_get(sel, i);
    }

    size_t new_cnt = 0;
    size_t new_primary = 0;
    bool first = true;
    for (size_t i = 0; i < cnt; i++) {
        if (i == drop_idx) {
            continue;
        }
        if (first) {
            (void)ec_sel_set_single(sel, saved[i].anchor, saved[i].head);
            first = false;
        } else {
            (void)ec_sel_add(sel, saved[i].anchor, saved[i].head);
        }
        if (i == old_primary) {
            new_primary = new_cnt;
        } else if (drop_idx == old_primary && i == old_primary + 1) {
            new_primary = new_cnt;
        }
        new_cnt++;
    }
    if (new_primary >= ec_sel_count(sel)) {
        new_primary = ec_sel_count(sel) - 1;
    }
    (void)ec_sel_set_primary(sel, new_primary);
    free(saved);
}

static void mc_report_status(mag_editor *ed, const mag_buffer *buf) {
    size_t cnt = ec_sel_count(buf->sel);
    size_t p = ec_sel_primary_index(buf->sel) + 1;
    if (cnt > 1) {
        mag_editor_set_status(ed, false, "cursor %zu/%zu", p, cnt);
    } else {
        mag_editor_set_status(ed, false, "1 cursor");
    }
}

static void mc_add_vertical(mag_editor *ed, int dir, size_t count) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t lines = ec_doc_line_count(buf->doc);
    ec_cursor pcur = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
    ec_pos ppos;
    if (ec_doc_byte_to_pos(buf->doc, pcur.head, &ppos) != EC_OK) {
        return;
    }
    size_t target_col = ppos.col;
    size_t orig_primary_head = pcur.head;

    for (size_t step = 0; step < count; step++) {
        size_t cnt = ec_sel_count(buf->sel);
        if (cnt >= MAG_MC_MAX_CURSORS) {
            break;
        }
        /* Extend upward from the top-most cursor, downward from bottom-most. */
        ec_cursor edge = ec_sel_get(buf->sel, dir < 0 ? 0 : cnt - 1);
        ec_pos epos;
        if (ec_doc_byte_to_pos(buf->doc, edge.head, &epos) != EC_OK) {
            break;
        }
        if (dir < 0 && epos.line == 0) {
            break;
        }
        if (dir > 0 && epos.line + 1 >= lines) {
            break;
        }
        ec_pos next_pos;
        next_pos.line = dir < 0 ? epos.line - 1 : epos.line + 1;
        next_pos.col = target_col;
        size_t new_off = 0;
        if (ec_doc_pos_to_byte(buf->doc, next_pos, &new_off) != EC_OK) {
            break;
        }
        new_off = clamp_normal_offset(buf->doc, new_off);
        (void)ec_sel_add(buf->sel, new_off, new_off);
    }

    /* Keep original main cursor as primary. */
    size_t final_cnt = ec_sel_count(buf->sel);
    for (size_t i = 0; i < final_cnt; i++) {
        if (ec_sel_get(buf->sel, i).head == orig_primary_head) {
            (void)ec_sel_set_primary(buf->sel, i);
            break;
        }
    }
    mc_report_status(ed, buf);
}

static void mc_select_all_pattern(mag_editor *ed, const char *needle,
                                  size_t needle_len) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL || needle == NULL || needle_len == 0) {
        return;
    }
    size_t orig_head = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;

    size_t pos = 0;
    size_t match = 0;
    size_t added = 0;
    size_t best_primary = 0;
    bool found_primary = false;

    while (added < MAG_MC_MAX_CURSORS &&
           ec_doc_find(buf->doc, pos, needle, needle_len, &match) == EC_OK) {
        size_t end_inc = ec_doc_prev_char(buf->doc, match + needle_len);
        if (added == 0) {
            (void)ec_sel_set_single(buf->sel, match, end_inc);
        } else {
            (void)ec_sel_add(buf->sel, match, end_inc);
        }
        if (!found_primary &&
            ((orig_head >= match && orig_head < match + needle_len) ||
             match >= orig_head)) {
            best_primary = ec_sel_count(buf->sel) - 1;
            found_primary = true;
        }
        added++;
        pos = match + needle_len;
    }

    if (added == 0) {
        mag_editor_set_status(ed, true, "no matches found");
        return;
    }

    if (best_primary < ec_sel_count(buf->sel)) {
        (void)ec_sel_set_primary(buf->sel, best_primary);
    }
    ed->mode = MAG_MODE_SELECT;
    ed->select_linewise = false;
    mc_report_status(ed, buf);
}

static void mc_select_all_word(mag_editor *ed) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }

    /* If already selecting, use the primary selection text as needle. */
    if (ed->mode == MAG_MODE_SELECT) {
        ec_cursor pcur = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
        ec_range r = selection_byte_range(buf->doc, pcur, false);
        if (r.end > r.start) {
            size_t len = r.end - r.start;
            char *needle = (char *)malloc(len + 1);
            if (needle != NULL) {
                (void)ec_doc_copy(buf->doc, r.start, needle, len);
                needle[len] = '\0';
                mc_select_all_pattern(ed, needle, len);
                free(needle);
            }
            return;
        }
    }

    /* Otherwise use the word under the primary cursor (or active search). */
    size_t head = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;
    ec_range wr;
    if (textobj_word_range(buf->doc, head, false, false, &wr) &&
        wr.end > wr.start && is_word_byte(doc_byte_at(buf->doc, wr.start))) {
        size_t wlen = wr.end - wr.start;
        char *word = (char *)malloc(wlen + 1);
        if (word != NULL) {
            (void)ec_doc_copy(buf->doc, wr.start, word, wlen);
            word[wlen] = '\0';
            free(ed->search_query);
            ed->search_query = word;
            update_search_marks(ed, ed->search_query);
            mc_select_all_pattern(ed, ed->search_query, wlen);
        }
        return;
    }

    if (ed->search_query != NULL && ed->search_query[0] != '\0') {
        mc_select_all_pattern(ed, ed->search_query, strlen(ed->search_query));
    } else {
        mag_editor_set_status(ed, true, "no word under cursor or active search");
    }
}

static void mc_cycle_primary(mag_editor *ed, int dir) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t cnt = ec_sel_count(buf->sel);
    if (cnt <= 1) {
        return;
    }
    size_t cur = ec_sel_primary_index(buf->sel);
    size_t next = (dir > 0) ? ((cur + 1) % cnt) : ((cur + cnt - 1) % cnt);
    (void)ec_sel_set_primary(buf->sel, next);
    mc_report_status(ed, buf);
}

static void mc_enter_insert(mag_editor *ed, mag_action act) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    size_t cnt = ec_sel_count(buf->sel);
    size_t old_primary = ec_sel_primary_index(buf->sel);
    size_t *targets = (size_t *)calloc(cnt, sizeof(*targets));
    if (targets == NULL) {
        return;
    }

    if (act == MAG_ACT_OPEN_BELOW || act == MAG_ACT_OPEN_ABOVE) {
        insert_tx_ensure(ed, buf->doc);
        for (size_t i = cnt; i > 0; i--) {
            size_t idx = i - 1;
            size_t h = ec_sel_get(buf->sel, idx).head;
            size_t ins = (act == MAG_ACT_OPEN_BELOW)
                             ? motion_line_end(buf->doc, h, true)
                             : motion_line_start(buf->doc, h);
            (void)ec_doc_insert(buf->doc, ins, "\n", 1);
            targets[idx] = (act == MAG_ACT_OPEN_BELOW) ? ins + 1 : ins;
        }
        /* Adjust earlier targets for newlines inserted before them. */
        for (size_t i = 0; i < cnt; i++) {
            targets[i] += i;
        }
    } else {
        for (size_t i = 0; i < cnt; i++) {
            ec_cursor c = ec_sel_get(buf->sel, i);
            size_t h = c.head;
            if (act == MAG_ACT_INSERT) {
                targets[i] = (ed->mode == MAG_MODE_SELECT)
                                 ? ec_cursor_range(c).start
                                 : h;
            } else if (act == MAG_ACT_INSERT_LINE_START) {
                targets[i] = motion_first_nonblank(buf->doc, h);
            } else if (act == MAG_ACT_APPEND) {
                size_t base = (ed->mode == MAG_MODE_SELECT)
                                  ? ec_cursor_range(c).end
                                  : h;
                if (base < ec_doc_byte_len(buf->doc) &&
                    doc_byte_at(buf->doc, base) != '\n') {
                    targets[i] = ec_doc_next_char(buf->doc, base);
                } else {
                    targets[i] = base;
                }
            } else if (act == MAG_ACT_APPEND_LINE_END) {
                targets[i] = motion_line_end(buf->doc, h, true);
            } else {
                targets[i] = h;
            }
        }
    }

    size_t primary_target = targets[old_primary < cnt ? old_primary : 0];
    (void)ec_sel_set_single(buf->sel, targets[0], targets[0]);
    for (size_t i = 1; i < cnt; i++) {
        (void)ec_sel_add(buf->sel, targets[i], targets[i]);
    }
    free(targets);

    size_t final_cnt = ec_sel_count(buf->sel);
    for (size_t i = 0; i < final_cnt; i++) {
        if (ec_sel_get(buf->sel, i).head == primary_target) {
            (void)ec_sel_set_primary(buf->sel, i);
            break;
        }
    }
    ed->mode = MAG_MODE_INSERT;
    ed->select_linewise = false;
}

/* --------------------------------------------------------------------------
 * Action Execution (Normal & Select modes)
 * -------------------------------------------------------------------------- */

static bool is_motion_action(mag_action act) {
    switch (act) {
    case MAG_ACT_LEFT:
    case MAG_ACT_DOWN:
    case MAG_ACT_UP:
    case MAG_ACT_RIGHT:
    case MAG_ACT_WORD_NEXT:
    case MAG_ACT_WORD_PREV:
    case MAG_ACT_WORD_END:
    case MAG_ACT_BIGWORD_NEXT:
    case MAG_ACT_BIGWORD_PREV:
    case MAG_ACT_BIGWORD_END:
    case MAG_ACT_PARA_PREV:
    case MAG_ACT_PARA_NEXT:
    case MAG_ACT_MATCH_BRACKET:
    case MAG_ACT_VIEW_TOP:
    case MAG_ACT_VIEW_MID:
    case MAG_ACT_VIEW_BOT:
    case MAG_ACT_LINE_START:
    case MAG_ACT_LINE_FIRST_NONBLANK:
    case MAG_ACT_LINE_END:
    case MAG_ACT_FILE_TOP:
    case MAG_ACT_FILE_END:
    case MAG_ACT_FIND_REPEAT:
    case MAG_ACT_FIND_REPEAT_REV:
    case MAG_ACT_HALF_PAGE_DOWN:
    case MAG_ACT_HALF_PAGE_UP:
    case MAG_ACT_PAGE_DOWN:
    case MAG_ACT_PAGE_UP:
        return true;
    default:
        return false;
    }
}

static bool compute_motion_from_offset(const mag_editor *ed,
                                       const mag_buffer *buf, size_t head,
                                       mag_action act, size_t count,
                                       bool for_operator, size_t *out_target,
                                       bool *out_inclusive,
                                       bool *out_linewise) {
    if (buf == NULL) {
        return false;
    }
    size_t view_h = ec_view_height(buf->view);
    size_t half_page = view_h > 2 ? view_h / 2 : 1;

    *out_inclusive = false;
    *out_linewise = false;

    switch (act) {
    case MAG_ACT_LEFT:
        *out_target = motion_left(buf->doc, head, count);
        return true;
    case MAG_ACT_RIGHT:
        *out_target = motion_right(buf->doc, head, count, for_operator);
        return true;
    case MAG_ACT_DOWN:
        *out_target = motion_vertical(buf->doc, head, 1, count);
        *out_linewise = for_operator;
        return true;
    case MAG_ACT_UP:
        *out_target = motion_vertical(buf->doc, head, -1, count);
        *out_linewise = for_operator;
        return true;
    case MAG_ACT_WORD_NEXT:
        *out_target = motion_word_next(buf->doc, head, count);
        return true;
    case MAG_ACT_WORD_PREV:
        *out_target = motion_word_prev(buf->doc, head, count);
        return true;
    case MAG_ACT_WORD_END:
        *out_target = motion_word_end(buf->doc, head, count);
        *out_inclusive = true;
        return true;
    case MAG_ACT_BIGWORD_NEXT:
        *out_target = motion_bigword_next(buf->doc, head, count);
        return true;
    case MAG_ACT_BIGWORD_PREV:
        *out_target = motion_bigword_prev(buf->doc, head, count);
        return true;
    case MAG_ACT_BIGWORD_END:
        *out_target = motion_bigword_end(buf->doc, head, count);
        *out_inclusive = true;
        return true;
    case MAG_ACT_PARA_PREV:
        *out_target = motion_paragraph(buf->doc, head, -1, count);
        *out_linewise = for_operator;
        return true;
    case MAG_ACT_PARA_NEXT:
        *out_target = motion_paragraph(buf->doc, head, 1, count);
        *out_linewise = for_operator;
        return true;
    case MAG_ACT_MATCH_BRACKET: {
        size_t match = head;
        if (!motion_match_bracket(buf->doc, head, &match)) {
            return false;
        }
        *out_target = match;
        *out_inclusive = true;
        return true;
    }
    case MAG_ACT_VIEW_TOP:
    case MAG_ACT_VIEW_MID:
    case MAG_ACT_VIEW_BOT: {
        ec_range vis = ec_view_visible_lines(buf->view);
        size_t target_line = vis.start;
        if (act == MAG_ACT_VIEW_MID && vis.end > vis.start) {
            target_line = vis.start + (vis.end - vis.start - 1) / 2;
        } else if (act == MAG_ACT_VIEW_BOT && vis.end > vis.start) {
            target_line = vis.end - 1;
        }
        ec_range lr;
        (void)ec_doc_line_range(buf->doc, target_line, false, &lr);
        *out_target = lr.start;
        *out_linewise = for_operator;
        return true;
    }
    case MAG_ACT_LINE_START:
        *out_target = motion_line_start(buf->doc, head);
        return true;
    case MAG_ACT_LINE_FIRST_NONBLANK:
        *out_target = motion_first_nonblank(buf->doc, head);
        return true;
    case MAG_ACT_LINE_END:
        *out_target = motion_line_end(buf->doc, head, for_operator);
        return true;
    case MAG_ACT_FILE_TOP: {
        size_t line = ed->count > 0 ? ed->count - 1 : 0;
        size_t max_l = ec_doc_line_count(buf->doc) - 1;
        if (line > max_l) {
            line = max_l;
        }
        ec_range lr;
        (void)ec_doc_line_range(buf->doc, line, false, &lr);
        *out_target = lr.start;
        *out_linewise = for_operator;
        return true;
    }
    case MAG_ACT_FILE_END: {
        size_t max_l = ec_doc_line_count(buf->doc) - 1;
        size_t line = (ed->count > 0 && ed->count - 1 <= max_l)
                          ? ed->count - 1
                          : max_l;
        ec_range lr;
        (void)ec_doc_line_range(buf->doc, line, false, &lr);
        *out_target = lr.start;
        *out_linewise = for_operator;
        return true;
    }
    case MAG_ACT_FIND_REPEAT:
    case MAG_ACT_FIND_REPEAT_REV: {
        if (ed->last_find_kind == MAG_CHAR_WAIT_NONE) {
            return false;
        }
        mag_char_wait kind = ed->last_find_kind;
        if (act == MAG_ACT_FIND_REPEAT_REV) {
            if (kind == MAG_CHAR_WAIT_FIND_FWD) {
                kind = MAG_CHAR_WAIT_FIND_BWD;
            } else if (kind == MAG_CHAR_WAIT_FIND_BWD) {
                kind = MAG_CHAR_WAIT_FIND_FWD;
            } else if (kind == MAG_CHAR_WAIT_TILL_FWD) {
                kind = MAG_CHAR_WAIT_TILL_BWD;
            } else if (kind == MAG_CHAR_WAIT_TILL_BWD) {
                kind = MAG_CHAR_WAIT_TILL_FWD;
            }
        }
        size_t target = head;
        if (!motion_find_char(buf->doc, head, kind, ed->last_find_cp, count,
                              &target)) {
            return false;
        }
        *out_target = target;
        *out_inclusive = (kind == MAG_CHAR_WAIT_FIND_FWD ||
                          kind == MAG_CHAR_WAIT_TILL_FWD);
        return true;
    }
    case MAG_ACT_HALF_PAGE_DOWN:
        *out_target = motion_vertical(buf->doc, head, 1, half_page * count);
        return true;
    case MAG_ACT_HALF_PAGE_UP:
        *out_target = motion_vertical(buf->doc, head, -1, half_page * count);
        return true;
    case MAG_ACT_PAGE_DOWN:
        *out_target = motion_vertical(buf->doc, head, 1, view_h * count);
        return true;
    case MAG_ACT_PAGE_UP:
        *out_target = motion_vertical(buf->doc, head, -1, view_h * count);
        return true;
    default:
        return false;
    }
}

static ec_range build_motion_op_range(const ec_doc *doc, size_t head,
                                      size_t target, bool inclusive,
                                      bool linewise) {
    ec_range r;
    r.start = head < target ? head : target;
    r.end = head < target ? target : head;

    if (linewise) {
        ec_pos ps;
        ec_pos pe;
        ec_range lrs;
        ec_range lre;
        if (ec_doc_byte_to_pos(doc, r.start, &ps) == EC_OK &&
            ec_doc_byte_to_pos(doc, r.end, &pe) == EC_OK &&
            ec_doc_line_range(doc, ps.line, true, &lrs) == EC_OK &&
            ec_doc_line_range(doc, pe.line, true, &lre) == EC_OK) {
            r.start = lrs.start;
            r.end = lre.end;
        }
    } else if (inclusive && r.end < ec_doc_byte_len(doc)) {
        r.end = ec_doc_next_char(doc, r.end);
    }
    return r;
}

static void execute_paste(mag_editor *ed, bool after) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL || ed->reg_data == NULL || ed->reg_len == 0) {
        return;
    }

    size_t sel_cnt = ec_sel_count(buf->sel);
    size_t primary = ec_sel_primary_index(buf->sel);

    if (sel_cnt > 1 && !ed->reg_linewise) {
        /* Multi-cursor characterwise paste across all cursors atomically. */
        size_t *ins_pos = (size_t *)calloc(sel_cnt, sizeof(*ins_pos));
        ec_cursor *new_curs = (ec_cursor *)calloc(sel_cnt, sizeof(*new_curs));
        if (ins_pos == NULL || new_curs == NULL) {
            free(ins_pos);
            free(new_curs);
            return;
        }
        size_t total = ec_doc_byte_len(buf->doc);
        for (size_t i = 0; i < sel_cnt; i++) {
            size_t h = ec_sel_get(buf->sel, i).head;
            size_t at = h;
            if (after && h < total && doc_byte_at(buf->doc, h) != '\n') {
                at = ec_doc_next_char(buf->doc, h);
            }
            ins_pos[i] = at;
        }
        if (ec_doc_tx_begin(buf->doc) == EC_OK) {
            for (size_t i = sel_cnt; i > 0; i--) {
                (void)ec_doc_insert(buf->doc, ins_pos[i - 1], ed->reg_data,
                                    ed->reg_len);
            }
            (void)ec_doc_tx_commit(buf->doc);
        }
        for (size_t i = 0; i < sel_cnt; i++) {
            size_t end = ins_pos[i] + (i + 1) * ed->reg_len;
            size_t dest =
                end > 0 ? ec_doc_prev_char(buf->doc, end) : 0;
            dest = clamp_normal_offset(buf->doc, dest);
            new_curs[i].anchor = dest;
            new_curs[i].head = dest;
        }
        sel_set_all_cursors(buf->sel, new_curs, sel_cnt, primary);
        free(ins_pos);
        free(new_curs);
        editor_ensure_cursor_visible(ed);
        return;
    }

    size_t head = ec_sel_get(buf->sel, primary).head;
    size_t insert_at = head;

    if (ed->reg_linewise) {
        ec_pos pos;
        ec_range lr;
        if (ec_doc_byte_to_pos(buf->doc, head, &pos) != EC_OK ||
            ec_doc_line_range(buf->doc, pos.line, true, &lr) != EC_OK) {
            return;
        }
        bool has_nl = (ed->reg_data[ed->reg_len - 1] == '\n');
        if (after) {
            insert_at = lr.end;
            bool need_lead_nl =
                (lr.end > lr.start && doc_byte_at(buf->doc, lr.end - 1) != '\n');
            if (ec_doc_tx_begin(buf->doc) == EC_OK) {
                if (need_lead_nl) {
                    (void)ec_doc_insert(buf->doc, insert_at, "\n", 1);
                    insert_at++;
                }
                (void)ec_doc_insert(buf->doc, insert_at, ed->reg_data,
                                    ed->reg_len);
                if (!has_nl && !need_lead_nl) {
                    (void)ec_doc_insert(buf->doc, insert_at + ed->reg_len, "\n",
                                        1);
                }
                (void)ec_doc_tx_commit(buf->doc);
            }
            set_primary_cursor(ed, insert_at, false, false);
        } else {
            insert_at = lr.start;
            if (ec_doc_tx_begin(buf->doc) == EC_OK) {
                (void)ec_doc_insert(buf->doc, insert_at, ed->reg_data,
                                    ed->reg_len);
                if (!has_nl) {
                    (void)ec_doc_insert(buf->doc, insert_at + ed->reg_len, "\n",
                                        1);
                }
                (void)ec_doc_tx_commit(buf->doc);
            }
            set_primary_cursor(ed, insert_at, false, false);
        }
        return;
    }

    if (after && head < ec_doc_byte_len(buf->doc) &&
        doc_byte_at(buf->doc, head) != '\n') {
        insert_at = ec_doc_next_char(buf->doc, head);
    }
    if (ec_doc_insert(buf->doc, insert_at, ed->reg_data, ed->reg_len) ==
        EC_OK) {
        size_t end = insert_at + ed->reg_len;
        size_t dest = end > insert_at ? ec_doc_prev_char(buf->doc, end) : end;
        set_primary_cursor(ed, dest, false, false);
    }
}

static void execute_join_lines(mag_editor *ed, size_t count) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }
    if (ec_doc_tx_begin(buf->doc) != EC_OK) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        size_t head = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;
        ec_pos pos;
        if (ec_doc_byte_to_pos(buf->doc, head, &pos) != EC_OK) {
            break;
        }
        if (pos.line + 1 >= ec_doc_line_count(buf->doc)) {
            break;
        }
        ec_range lr;
        ec_range next_lr;
        if (ec_doc_line_range(buf->doc, pos.line, false, &lr) != EC_OK ||
            ec_doc_line_range(buf->doc, pos.line + 1, false, &next_lr) !=
                EC_OK) {
            break;
        }
        size_t skip = next_lr.start;
        while (skip < next_lr.end && is_blank_byte(doc_byte_at(buf->doc, skip))) {
            skip++;
        }
        size_t del_len = skip - lr.end;
        bool add_space = (lr.end > lr.start && skip < next_lr.end);
        (void)ec_doc_replace(buf->doc, lr.end, del_len, add_space ? " " : "",
                             add_space ? 1 : 0);
        set_primary_cursor(ed, lr.end, false, false);
    }
    (void)ec_doc_tx_commit(buf->doc);
}

static void enter_prompt(mag_editor *ed, mag_prompt_kind kind) {
    reset_pending(ed);
    ed->prompt_prev_mode = ed->mode;
    ed->mode = MAG_MODE_COMMAND;
    ed->prompt_kind = kind;
    ed->prompt_len = 0;
    ed->prompt_buf[0] = '\0';
}

static void execute_action(mag_editor *ed, mag_action act) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }

    size_t count = effective_count(ed);
    size_t head = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;

    /* Motion dispatch: uniformly multi-cursor for Normal, Select, and d/c/y! */
    if (is_motion_action(act)) {
        size_t sel_cnt = ec_sel_count(buf->sel);
        size_t primary = ec_sel_primary_index(buf->sel);
        bool for_op = (ed->pending_op != MAG_OP_NONE);

        if (for_op) {
            ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
            if (ranges == NULL) {
                reset_pending(ed);
                return;
            }
            size_t valid = 0;
            size_t p_out = 0;
            bool any_linewise = false;
            for (size_t i = 0; i < sel_cnt; i++) {
                size_t ch = ec_sel_get(buf->sel, i).head;
                size_t target = ch;
                bool inclusive = false;
                bool linewise = false;
                if (compute_motion_from_offset(ed, buf, ch, act, count, true,
                                               &target, &inclusive,
                                               &linewise)) {
                    if (i == primary) {
                        p_out = valid;
                    }
                    ranges[valid++] = build_motion_op_range(
                        buf->doc, ch, target, inclusive, linewise);
                    if (linewise) {
                        any_linewise = true;
                    }
                }
            }
            mag_operator op = ed->pending_op;
            reset_pending(ed);
            if (valid > 0) {
                apply_operator_ranges(ed, op, ranges, valid, p_out,
                                      any_linewise);
            }
            free(ranges);
            return;
        }

        /* Non-operator motion: move every active cursor (preserving anchor in
         * Select mode!). */
        ec_cursor *moved = (ec_cursor *)calloc(sel_cnt, sizeof(*moved));
        if (moved == NULL) {
            reset_pending(ed);
            return;
        }
        bool keep_anchor = (ed->mode == MAG_MODE_SELECT);
        for (size_t i = 0; i < sel_cnt; i++) {
            ec_cursor c = ec_sel_get(buf->sel, i);
            size_t target = c.head;
            bool inclusive = false;
            bool linewise = false;
            if (compute_motion_from_offset(ed, buf, c.head, act, count, false,
                                           &target, &inclusive, &linewise)) {
                target = clamp_normal_offset(buf->doc, target);
            }
            moved[i].anchor = keep_anchor ? c.anchor : target;
            moved[i].head = target;
        }
        sel_set_all_cursors(buf->sel, moved, sel_cnt, primary);
        free(moved);
        reset_pending(ed);
        editor_ensure_cursor_visible(ed);
        return;
    }

    /* Text object dispatch (multi-cursor for both Select mode and d/c/y!). */
    if (is_textobj_action(act)) {
        size_t sel_cnt = ec_sel_count(buf->sel);
        size_t primary = ec_sel_primary_index(buf->sel);
        ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
        ec_cursor *sel_curs = (ec_cursor *)calloc(sel_cnt, sizeof(*sel_curs));
        if (ranges == NULL || sel_curs == NULL) {
            free(ranges);
            free(sel_curs);
            reset_pending(ed);
            return;
        }

        size_t valid = 0;
        size_t p_out = 0;
        bool any_linewise = false;
        for (size_t i = 0; i < sel_cnt; i++) {
            ec_cursor c = ec_sel_get(buf->sel, i);
            ec_range r;
            bool lw = false;
            if (compute_textobj_range(buf->doc, c.head, act, &r, &lw)) {
                if (i == primary) {
                    p_out = valid;
                }
                ranges[valid] = r;
                size_t end_inc = r.end > r.start
                                     ? ec_doc_prev_char(buf->doc, r.end)
                                     : r.start;
                sel_curs[valid].anchor = r.start;
                sel_curs[valid].head = end_inc;
                valid++;
                if (lw) {
                    any_linewise = true;
                }
            }
        }

        if (valid > 0) {
            if (ed->pending_op != MAG_OP_NONE) {
                mag_operator op = ed->pending_op;
                reset_pending(ed);
                apply_operator_ranges(ed, op, ranges, valid, p_out,
                                      any_linewise);
            } else {
                ed->mode = MAG_MODE_SELECT;
                ed->select_linewise = any_linewise;
                sel_set_all_cursors(buf->sel, sel_curs, valid, p_out);
                reset_pending(ed);
                editor_ensure_cursor_visible(ed);
            }
        } else {
            reset_pending(ed);
        }

        free(ranges);
        free(sel_curs);
        return;
    }

    /* Char-arg motion starters work both standalone and with pending ops. */
    if (act == MAG_ACT_FIND_FWD || act == MAG_ACT_FIND_BWD ||
        act == MAG_ACT_TILL_FWD || act == MAG_ACT_TILL_BWD) {
        if (act == MAG_ACT_FIND_FWD) {
            ed->char_wait = MAG_CHAR_WAIT_FIND_FWD;
        } else if (act == MAG_ACT_FIND_BWD) {
            ed->char_wait = MAG_CHAR_WAIT_FIND_BWD;
        } else if (act == MAG_ACT_TILL_FWD) {
            ed->char_wait = MAG_CHAR_WAIT_TILL_FWD;
        } else {
            ed->char_wait = MAG_CHAR_WAIT_TILL_BWD;
        }
        ed->pending_len = 0;
        return;
    }

    /* Operators (d, c, y). */
    if (act == MAG_ACT_OP_DELETE || act == MAG_ACT_OP_CHANGE ||
        act == MAG_ACT_OP_YANK) {
        mag_operator op = (act == MAG_ACT_OP_DELETE)
                              ? MAG_OP_DELETE
                              : ((act == MAG_ACT_OP_CHANGE) ? MAG_OP_CHANGE
                                                            : MAG_OP_YANK);
        if (ed->mode == MAG_MODE_SELECT) {
            reset_pending(ed);
            apply_operator_on_selection(ed, op);
            return;
        }
        if (ed->pending_op == op) {
            reset_pending(ed);
            apply_operator_on_lines(ed, op, count);
            return;
        }
        ed->pending_op = op;
        ed->pending_len = 0;
        return;
    }

    /* Non-motion actions cancel any stale pending operator. */
    ed->pending_op = MAG_OP_NONE;
    ed->pending_len = 0;

    switch (act) {
    case MAG_ACT_INSERT:
    case MAG_ACT_INSERT_LINE_START:
    case MAG_ACT_APPEND:
    case MAG_ACT_APPEND_LINE_END:
    case MAG_ACT_OPEN_BELOW:
    case MAG_ACT_OPEN_ABOVE:
        mc_enter_insert(ed, act);
        break;
    case MAG_ACT_UNDO: {
        size_t undone = 0;
        for (size_t i = 0; i < count && ec_doc_can_undo(buf->doc); i++) {
            if (ec_doc_undo(buf->doc) == EC_OK) {
                undone++;
            }
        }
        if (undone == 0) {
            mag_editor_set_status(ed, false, "already at oldest change");
        } else {
            sel_collapse_anchors_keep_all(buf);
            editor_ensure_cursor_visible(ed);
        }
        break;
    }
    case MAG_ACT_REDO: {
        size_t redone = 0;
        for (size_t i = 0; i < count && ec_doc_can_redo(buf->doc); i++) {
            if (ec_doc_redo(buf->doc) == EC_OK) {
                redone++;
            }
        }
        if (redone == 0) {
            mag_editor_set_status(ed, false, "already at newest change");
        } else {
            sel_collapse_anchors_keep_all(buf);
            editor_ensure_cursor_visible(ed);
        }
        break;
    }
    case MAG_ACT_DELETE_CHAR: {
        size_t sel_cnt = ec_sel_count(buf->sel);
        size_t primary = ec_sel_primary_index(buf->sel);
        ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
        if (ranges == NULL) {
            break;
        }
        size_t valid = 0;
        size_t p_out = 0;
        for (size_t i = 0; i < sel_cnt; i++) {
            size_t ch = ec_sel_get(buf->sel, i).head;
            ec_pos pos;
            ec_range lr;
            if (ec_doc_byte_to_pos(buf->doc, ch, &pos) == EC_OK &&
                ec_doc_line_range(buf->doc, pos.line, false, &lr) == EC_OK &&
                ch < lr.end) {
                size_t end = ch;
                for (size_t k = 0; k < count && end < lr.end; k++) {
                    end = ec_doc_next_char(buf->doc, end);
                }
                if (i == primary) {
                    p_out = valid;
                }
                ranges[valid].start = ch;
                ranges[valid].end = end;
                valid++;
            }
        }
        if (valid > 0) {
            apply_operator_ranges(ed, MAG_OP_DELETE, ranges, valid, p_out,
                                  false);
        }
        free(ranges);
        break;
    }
    case MAG_ACT_DELETE_TO_EOL:
    case MAG_ACT_CHANGE_TO_EOL:
    case MAG_ACT_YANK_TO_EOL: {
        size_t sel_cnt = ec_sel_count(buf->sel);
        size_t primary = ec_sel_primary_index(buf->sel);
        ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
        if (ranges == NULL) {
            break;
        }
        for (size_t i = 0; i < sel_cnt; i++) {
            size_t ch = ec_sel_get(buf->sel, i).head;
            ranges[i].start = ch;
            ranges[i].end = motion_line_end(buf->doc, ch, true);
        }
        mag_operator op = (act == MAG_ACT_DELETE_TO_EOL)
                              ? MAG_OP_DELETE
                              : ((act == MAG_ACT_CHANGE_TO_EOL) ? MAG_OP_CHANGE
                                                                : MAG_OP_YANK);
        apply_operator_ranges(ed, op, ranges, sel_cnt, primary, false);
        free(ranges);
        break;
    }
    case MAG_ACT_PASTE_AFTER:
        execute_paste(ed, true);
        break;
    case MAG_ACT_PASTE_BEFORE:
        execute_paste(ed, false);
        break;
    case MAG_ACT_JOIN_LINES:
        execute_join_lines(ed, count);
        break;
    case MAG_ACT_REPLACE_CHAR:
        ed->char_wait = MAG_CHAR_WAIT_REPLACE;
        return;
    case MAG_ACT_SELECT_CHAR:
        if (ed->mode == MAG_MODE_SELECT && !ed->select_linewise) {
            ed->mode = MAG_MODE_NORMAL;
            sel_collapse_anchors_keep_all(buf);
        } else {
            ed->mode = MAG_MODE_SELECT;
            ed->select_linewise = false;
            sel_collapse_anchors_keep_all(buf);
        }
        break;
    case MAG_ACT_SELECT_LINE:
        if (ed->mode == MAG_MODE_SELECT && ed->select_linewise) {
            ed->mode = MAG_MODE_NORMAL;
            ed->select_linewise = false;
            sel_collapse_anchors_keep_all(buf);
        } else {
            ed->mode = MAG_MODE_SELECT;
            ed->select_linewise = true;
            sel_collapse_anchors_keep_all(buf);
        }
        break;
    case MAG_ACT_EXTEND_LINE: {
        /* Kakoune/Helix ergonomic line selection across all active cursors! */
        size_t sel_cnt = ec_sel_count(buf->sel);
        size_t primary = ec_sel_primary_index(buf->sel);
        size_t total_lines = ec_doc_line_count(buf->doc);
        ec_cursor *next_curs = (ec_cursor *)calloc(sel_cnt, sizeof(*next_curs));
        if (next_curs == NULL) {
            break;
        }
        bool extending = (ed->mode == MAG_MODE_SELECT && ed->select_linewise);
        for (size_t i = 0; i < sel_cnt; i++) {
            ec_cursor c = ec_sel_get(buf->sel, i);
            ec_pos pos;
            if (ec_doc_byte_to_pos(buf->doc, c.head, &pos) != EC_OK) {
                next_curs[i] = c;
                continue;
            }
            if (!extending) {
                ec_range lr;
                (void)ec_doc_line_range(buf->doc, pos.line, false, &lr);
                size_t end_line = (pos.line + count - 1 < total_lines)
                                      ? pos.line + count - 1
                                      : total_lines - 1;
                ec_range end_lr;
                (void)ec_doc_line_range(buf->doc, end_line, false, &end_lr);
                size_t h = end_lr.end > end_lr.start
                               ? ec_doc_prev_char(buf->doc, end_lr.end)
                               : end_lr.start;
                next_curs[i].anchor = lr.start;
                next_curs[i].head = h;
            } else {
                size_t next_line = (pos.line + count < total_lines)
                                       ? pos.line + count
                                       : total_lines - 1;
                ec_range end_lr;
                (void)ec_doc_line_range(buf->doc, next_line, false, &end_lr);
                size_t h = end_lr.end > end_lr.start
                               ? ec_doc_prev_char(buf->doc, end_lr.end)
                               : end_lr.start;
                next_curs[i].anchor = c.anchor;
                next_curs[i].head = h;
            }
        }
        ed->mode = MAG_MODE_SELECT;
        ed->select_linewise = true;
        sel_set_all_cursors(buf->sel, next_curs, sel_cnt, primary);
        free(next_curs);
        break;
    }
    case MAG_ACT_COLLAPSE_SEL:
        ed->mode = MAG_MODE_NORMAL;
        ed->select_linewise = false;
        sel_collapse_anchors_keep_all(buf);
        break;
    case MAG_ACT_MULTI_NEXT:
        multi_cursor_add_next(ed);
        break;
    case MAG_ACT_MC_ADD_ABOVE:
        mc_add_vertical(ed, -1, count);
        break;
    case MAG_ACT_MC_ADD_BELOW:
        mc_add_vertical(ed, 1, count);
        break;
    case MAG_ACT_MC_ALL_WORD:
        mc_select_all_word(ed);
        break;
    case MAG_ACT_MC_ALL_SEARCH:
        if (ed->search_query != NULL && ed->search_query[0] != '\0') {
            mc_select_all_pattern(ed, ed->search_query,
                                  strlen(ed->search_query));
        } else {
            mag_editor_set_status(ed, true, "no active search pattern");
        }
        break;
    case MAG_ACT_MC_NEXT_PRIMARY:
        mc_cycle_primary(ed, 1);
        break;
    case MAG_ACT_MC_PREV_PRIMARY:
        mc_cycle_primary(ed, -1);
        break;
    case MAG_ACT_MC_KEEP_PRIMARY:
        ec_sel_clear_secondary(buf->sel);
        mc_report_status(ed, buf);
        break;
    case MAG_ACT_MC_REMOVE_PRIMARY:
        sel_rebuild_without(buf->sel, ec_sel_primary_index(buf->sel));
        mc_report_status(ed, buf);
        break;
    case MAG_ACT_MC_REMOVE_FIRST:
        sel_rebuild_without(buf->sel, 0);
        mc_report_status(ed, buf);
        break;
    case MAG_ACT_MC_REMOVE_LAST: {
        size_t cnt = ec_sel_count(buf->sel);
        if (cnt > 1) {
            sel_rebuild_without(buf->sel, cnt - 1);
        }
        mc_report_status(ed, buf);
        break;
    }
    case MAG_ACT_PROMPT_COMMAND:
        enter_prompt(ed, MAG_PROMPT_COMMAND);
        return;
    case MAG_ACT_PROMPT_SEARCH:
        enter_prompt(ed, MAG_PROMPT_SEARCH);
        return;
    case MAG_ACT_SEARCH_NEXT:
        search_jump(ed, true, false);
        break;
    case MAG_ACT_SEARCH_PREV:
        search_jump(ed, false, false);
        break;
    case MAG_ACT_SEARCH_WORD_FWD:
    case MAG_ACT_SEARCH_WORD_BWD: {
        ec_range wr;
        if (textobj_word_range(buf->doc, head, false, false, &wr) &&
            wr.end > wr.start && is_word_byte(doc_byte_at(buf->doc, wr.start))) {
            size_t wlen = wr.end - wr.start;
            char *word = (char *)malloc(wlen + 1);
            if (word != NULL) {
                (void)ec_doc_copy(buf->doc, wr.start, word, wlen);
                word[wlen] = '\0';
                free(ed->search_query);
                ed->search_query = word;
                update_search_marks(ed, ed->search_query);
                search_jump(ed, act == MAG_ACT_SEARCH_WORD_FWD, false);
            }
        }
        break;
    }
    case MAG_ACT_PROMPT_PIPE_FILTER:
        enter_prompt(ed, MAG_PROMPT_PIPE_FILTER);
        return;
    case MAG_ACT_PROMPT_PIPE_INSERT:
        enter_prompt(ed, MAG_PROMPT_PIPE_INSERT);
        return;
    case MAG_ACT_PROMPT_PIPE_RUN:
        enter_prompt(ed, MAG_PROMPT_PIPE_RUN);
        return;
    case MAG_ACT_NAV_FILES:
    case MAG_ACT_NAV_GREP:
    case MAG_ACT_NAV_BUFFERS:
        if (ed->nav_handler != NULL) {
            (void)ed->nav_handler(ed, act, ed->nav_ctx);
        } else {
            mag_editor_set_status(ed, false, "navigation handler not wired");
        }
        break;
    case MAG_ACT_BUF_ALT:
        if (mag_bufmgr_switch_alternate(ed->bufmgr) != NULL) {
            mag_editor_set_status(ed, false, "%s",
                                  mag_buffer_display_name(
                                      mag_editor_current_buf(ed)));
        }
        break;
    case MAG_ACT_BUF_NEXT:
        if (mag_bufmgr_switch_next(ed->bufmgr) != NULL) {
            mag_editor_set_status(ed, false, "%s",
                                  mag_buffer_display_name(
                                      mag_editor_current_buf(ed)));
        }
        break;
    case MAG_ACT_BUF_PREV:
        if (mag_bufmgr_switch_prev(ed->bufmgr) != NULL) {
            mag_editor_set_status(ed, false, "%s",
                                  mag_buffer_display_name(
                                      mag_editor_current_buf(ed)));
        }
        break;
    default:
        break;
    }

    ed->count = 0;
    editor_ensure_cursor_visible(ed);
}

/* --------------------------------------------------------------------------
 * Mode Handlers: INSERT, COMMAND, NORMAL/SELECT
 * -------------------------------------------------------------------------- */

static void handle_insert_key(mag_editor *ed, mag_key key) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }

    if (key.kind == MAG_KEY_ESC ||
        (key.kind == MAG_KEY_CHAR && key.mods == MAG_MOD_CTRL &&
         key.cp == '[')) {
        insert_tx_finish(ed, buf->doc);
        ed->mode = MAG_MODE_NORMAL;
        size_t cnt = ec_sel_count(buf->sel);
        if (cnt <= 1) {
            size_t head =
                ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;
            ec_pos pos;
            if (ec_doc_byte_to_pos(buf->doc, head, &pos) == EC_OK &&
                pos.col > 0) {
                head = ec_doc_prev_char(buf->doc, head);
            }
            set_primary_cursor(ed, head, false, false);
        } else {
            /* Preserve all cursors on Insert <Esc> so multi-cursor editing can
             * continue; pressing <Esc> again in Normal collapses to primary. */
            size_t old_primary = ec_sel_primary_index(buf->sel);
            size_t *heads = (size_t *)calloc(cnt, sizeof(*heads));
            if (heads != NULL) {
                for (size_t i = 0; i < cnt; i++) {
                    size_t h = ec_sel_get(buf->sel, i).head;
                    ec_pos pos;
                    if (ec_doc_byte_to_pos(buf->doc, h, &pos) == EC_OK &&
                        pos.col > 0) {
                        h = ec_doc_prev_char(buf->doc, h);
                    }
                    heads[i] = clamp_normal_offset(buf->doc, h);
                }
                size_t phead = heads[old_primary < cnt ? old_primary : 0];
                (void)ec_sel_set_single(buf->sel, heads[0], heads[0]);
                for (size_t i = 1; i < cnt; i++) {
                    (void)ec_sel_add(buf->sel, heads[i], heads[i]);
                }
                free(heads);
                size_t fcnt = ec_sel_count(buf->sel);
                for (size_t i = 0; i < fcnt; i++) {
                    if (ec_sel_get(buf->sel, i).head == phead) {
                        (void)ec_sel_set_primary(buf->sel, i);
                        break;
                    }
                }
                editor_ensure_cursor_visible(ed);
            }
        }
        return;
    }

    if (key.kind == MAG_KEY_LEFT || key.kind == MAG_KEY_RIGHT ||
        key.kind == MAG_KEY_UP || key.kind == MAG_KEY_DOWN) {
        size_t cnt = ec_sel_count(buf->sel);
        size_t primary = ec_sel_primary_index(buf->sel);
        ec_cursor *moved = (ec_cursor *)calloc(cnt, sizeof(*moved));
        if (moved != NULL) {
            for (size_t i = 0; i < cnt; i++) {
                size_t h = ec_sel_get(buf->sel, i).head;
                if (key.kind == MAG_KEY_LEFT) {
                    h = motion_left(buf->doc, h, 1);
                } else if (key.kind == MAG_KEY_RIGHT) {
                    h = motion_right(buf->doc, h, 1, true);
                } else if (key.kind == MAG_KEY_UP) {
                    h = motion_vertical(buf->doc, h, -1, 1);
                } else {
                    h = motion_vertical(buf->doc, h, 1, 1);
                }
                moved[i].anchor = h;
                moved[i].head = h;
            }
            sel_set_all_cursors(buf->sel, moved, cnt, primary);
            free(moved);
            editor_ensure_cursor_visible(ed);
        }
        return;
    }

    if (key.kind == MAG_KEY_BACKSPACE ||
        (key.kind == MAG_KEY_CHAR && key.mods == MAG_MOD_CTRL &&
         key.cp == 'h')) {
        size_t cnt = ec_sel_count(buf->sel);
        insert_tx_ensure(ed, buf->doc);
        for (size_t i = cnt; i > 0; i--) {
            ec_cursor c = ec_sel_get(buf->sel, i - 1);
            if (c.head > 0) {
                size_t prev = ec_doc_prev_char(buf->doc, c.head);
                (void)ec_doc_delete(buf->doc, prev, c.head - prev);
            }
        }
        editor_ensure_cursor_visible(ed);
        return;
    }

    if (key.kind == MAG_KEY_DELETE) {
        size_t cnt = ec_sel_count(buf->sel);
        size_t total = ec_doc_byte_len(buf->doc);
        insert_tx_ensure(ed, buf->doc);
        for (size_t i = cnt; i > 0; i--) {
            ec_cursor c = ec_sel_get(buf->sel, i - 1);
            if (c.head < total) {
                size_t next = ec_doc_next_char(buf->doc, c.head);
                (void)ec_doc_delete(buf->doc, c.head, next - c.head);
            }
        }
        editor_ensure_cursor_visible(ed);
        return;
    }

    char utf8[4];
    size_t len = 0;
    if (key.kind == MAG_KEY_ENTER) {
        utf8[0] = '\n';
        len = 1;
    } else if (key.kind == MAG_KEY_TAB) {
        utf8[0] = '\t';
        len = 1;
    } else if (key.kind == MAG_KEY_CHAR &&
               (key.mods & (MAG_MOD_CTRL | MAG_MOD_ALT)) == 0) {
        len = ec_utf8_encode(key.cp, utf8);
    }

    if (len > 0) {
        insert_tx_ensure(ed, buf->doc);
        size_t cnt = ec_sel_count(buf->sel);
        if (cnt == 1) {
            size_t head = ec_sel_get(buf->sel, 0).head;
            if (ec_doc_insert(buf->doc, head, utf8, len) == EC_OK) {
                (void)ec_sel_set_single(buf->sel, head + len, head + len);
            }
        } else {
            /* Insert at every cursor back-to-front inside the active tx. */
            size_t old_primary = ec_sel_primary_index(buf->sel);
            size_t *positions = (size_t *)calloc(cnt, sizeof(*positions));
            if (positions != NULL) {
                for (size_t i = 0; i < cnt; i++) {
                    positions[i] = ec_sel_get(buf->sel, i).head;
                }
                for (size_t i = cnt; i > 0; i--) {
                    (void)ec_doc_insert(buf->doc, positions[i - 1], utf8, len);
                }
                (void)ec_sel_set_single(buf->sel, positions[0] + len,
                                        positions[0] + len);
                for (size_t i = 1; i < cnt; i++) {
                    size_t shifted = positions[i] + (i + 1) * len;
                    (void)ec_sel_add(buf->sel, shifted, shifted);
                }
                if (old_primary < ec_sel_count(buf->sel)) {
                    (void)ec_sel_set_primary(buf->sel, old_primary);
                }
                free(positions);
            }
        }
        editor_ensure_cursor_visible(ed);
    }
}

static void handle_command_key(mag_editor *ed, mag_key key) {
    if (key.kind == MAG_KEY_ESC) {
        ed->mode = (ed->prompt_prev_mode == MAG_MODE_SELECT) ? MAG_MODE_SELECT
                                                             : MAG_MODE_NORMAL;
        ed->prompt_kind = MAG_PROMPT_NONE;
        ed->prompt_len = 0;
        ed->prompt_buf[0] = '\0';
        return;
    }

    if (key.kind == MAG_KEY_BACKSPACE) {
        if (ed->prompt_len == 0) {
            ed->mode = (ed->prompt_prev_mode == MAG_MODE_SELECT)
                           ? MAG_MODE_SELECT
                           : MAG_MODE_NORMAL;
            ed->prompt_kind = MAG_PROMPT_NONE;
            return;
        }
        ed->prompt_len = ec_utf8_prev_boundary(ed->prompt_buf, ed->prompt_len);
        ed->prompt_buf[ed->prompt_len] = '\0';
        return;
    }

    if (key.kind == MAG_KEY_ENTER) {
        mag_prompt_kind kind = ed->prompt_kind;
        char submitted[MAG_PROMPT_MAX];
        memcpy(submitted, ed->prompt_buf, ed->prompt_len + 1);

        ed->mode = MAG_MODE_NORMAL;
        ed->prompt_kind = MAG_PROMPT_NONE;
        ed->prompt_len = 0;
        ed->prompt_buf[0] = '\0';

        if (kind == MAG_PROMPT_COMMAND) {
            (void)mag_editor_exec_command(ed, submitted);
        } else if (kind == MAG_PROMPT_SEARCH) {
            if (submitted[0] != '\0') {
                free(ed->search_query);
                size_t slen = strlen(submitted);
                ed->search_query = (char *)malloc(slen + 1);
                if (ed->search_query != NULL) {
                    memcpy(ed->search_query, submitted, slen + 1);
                }
            }
            update_search_marks(ed, ed->search_query);
            search_jump(ed, true, true);
        } else if (kind == MAG_PROMPT_PIPE_FILTER ||
                   kind == MAG_PROMPT_PIPE_INSERT ||
                   kind == MAG_PROMPT_PIPE_RUN) {
            if (ed->pipe_handler != NULL) {
                (void)ed->pipe_handler(ed, kind, submitted, ed->pipe_ctx);
            } else {
                mag_editor_set_status(ed, false, "pipe engine not wired");
            }
        }
        return;
    }

    if (key.kind == MAG_KEY_CHAR &&
        (key.mods & (MAG_MOD_CTRL | MAG_MOD_ALT)) == 0) {
        char utf8[4];
        size_t len = ec_utf8_encode(key.cp, utf8);
        if (len > 0 && ed->prompt_len + len < MAG_PROMPT_MAX) {
            memcpy(ed->prompt_buf + ed->prompt_len, utf8, len);
            ed->prompt_len += len;
            ed->prompt_buf[ed->prompt_len] = '\0';
        }
    }
}

static void handle_char_wait(mag_editor *ed, mag_key key) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL || key.kind == MAG_KEY_ESC) {
        reset_pending(ed);
        return;
    }
    if (key.kind != MAG_KEY_CHAR ||
        (key.mods & (MAG_MOD_CTRL | MAG_MOD_ALT)) != 0) {
        reset_pending(ed);
        return;
    }

    mag_char_wait wait = ed->char_wait;
    ed->char_wait = MAG_CHAR_WAIT_NONE;

    if (wait == MAG_CHAR_WAIT_REPLACE) {
        char utf8[4];
        size_t ulen = ec_utf8_encode(key.cp, utf8);
        if (ulen > 0) {
            size_t sel_cnt = ec_sel_count(buf->sel);
            size_t primary = ec_sel_primary_index(buf->sel);
            ec_cursor *new_curs = (ec_cursor *)calloc(sel_cnt, sizeof(*new_curs));
            size_t *starts = (size_t *)calloc(sel_cnt, sizeof(*starts));
            size_t *del_lens = (size_t *)calloc(sel_cnt, sizeof(*del_lens));
            if (new_curs != NULL && starts != NULL && del_lens != NULL) {
                size_t valid = 0;
                for (size_t i = 0; i < sel_cnt; i++) {
                    size_t ch = ec_sel_get(buf->sel, i).head;
                    ec_pos pos;
                    ec_range lr;
                    if (ec_doc_byte_to_pos(buf->doc, ch, &pos) == EC_OK &&
                        ec_doc_line_range(buf->doc, pos.line, false, &lr) ==
                            EC_OK &&
                        ch < lr.end) {
                        size_t next = ec_doc_next_char(buf->doc, ch);
                        starts[valid] = ch;
                        del_lens[valid] = next - ch;
                        valid++;
                    }
                }
                bool tx_started = (valid > 1) && !ec_doc_tx_active(buf->doc) &&
                                  (ec_doc_tx_begin(buf->doc) == EC_OK);
                for (size_t i = valid; i > 0; i--) {
                    (void)ec_doc_replace(buf->doc, starts[i - 1],
                                         del_lens[i - 1], utf8, ulen);
                }
                if (tx_started) {
                    (void)ec_doc_tx_commit(buf->doc);
                }
                size_t cur_cnt = ec_sel_count(buf->sel);
                for (size_t i = 0; i < cur_cnt && i < sel_cnt; i++) {
                    size_t h =
                        clamp_normal_offset(buf->doc, ec_sel_get(buf->sel, i).head);
                    new_curs[i].anchor = h;
                    new_curs[i].head = h;
                }
                if (cur_cnt > 0) {
                    sel_set_all_cursors(buf->sel, new_curs,
                                        cur_cnt < sel_cnt ? cur_cnt : sel_cnt,
                                        primary);
                }
            }
            free(new_curs);
            free(starts);
            free(del_lens);
        }
        reset_pending(ed);
        return;
    }

    ed->last_find_kind = wait;
    ed->last_find_cp = key.cp;

    size_t sel_cnt = ec_sel_count(buf->sel);
    size_t primary = ec_sel_primary_index(buf->sel);
    size_t cnt = effective_count(ed);
    bool inclusive = (wait == MAG_CHAR_WAIT_FIND_FWD ||
                      wait == MAG_CHAR_WAIT_TILL_FWD);

    if (ed->pending_op != MAG_OP_NONE) {
        ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
        if (ranges != NULL) {
            size_t valid = 0;
            size_t p_out = 0;
            for (size_t i = 0; i < sel_cnt; i++) {
                size_t ch = ec_sel_get(buf->sel, i).head;
                size_t target = ch;
                if (motion_find_char(buf->doc, ch, wait, key.cp, cnt,
                                     &target)) {
                    if (i == primary) {
                        p_out = valid;
                    }
                    ranges[valid++] = build_motion_op_range(buf->doc, ch,
                                                            target, inclusive,
                                                            false);
                }
            }
            mag_operator op = ed->pending_op;
            reset_pending(ed);
            if (valid > 0) {
                apply_operator_ranges(ed, op, ranges, valid, p_out, false);
            }
            free(ranges);
        } else {
            reset_pending(ed);
        }
        return;
    }

    ec_cursor *moved = (ec_cursor *)calloc(sel_cnt, sizeof(*moved));
    if (moved != NULL) {
        bool keep_anchor = (ed->mode == MAG_MODE_SELECT);
        for (size_t i = 0; i < sel_cnt; i++) {
            ec_cursor c = ec_sel_get(buf->sel, i);
            size_t target = c.head;
            if (motion_find_char(buf->doc, c.head, wait, key.cp, cnt,
                                 &target)) {
                target = clamp_normal_offset(buf->doc, target);
            }
            moved[i].anchor = keep_anchor ? c.anchor : target;
            moved[i].head = target;
        }
        sel_set_all_cursors(buf->sel, moved, sel_cnt, primary);
        free(moved);
        editor_ensure_cursor_visible(ed);
    }
    reset_pending(ed);
}

static void handle_modal_key(mag_editor *ed, mag_key key) {
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }

    if (ed->char_wait != MAG_CHAR_WAIT_NONE) {
        handle_char_wait(ed, key);
        return;
    }

    if (key.kind == MAG_KEY_ESC) {
        if (ed->popup_visible) {
            mag_editor_close_popup(ed);
            return;
        }
        if (ed->pending_len > 0 || ed->pending_op != MAG_OP_NONE ||
            ed->count > 0) {
            reset_pending(ed);
            return;
        }
        if (ed->mode == MAG_MODE_SELECT) {
            ed->mode = MAG_MODE_NORMAL;
            ed->select_linewise = false;
            sel_collapse_anchors_keep_all(buf);
            return;
        }
        ec_sel_clear_secondary(buf->sel);
        ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SEARCH);
        ed->status_msg[0] = '\0';
        ed->status_is_error = false;
        return;
    }

    /* Numeric count prefix when no keymap prefix is pending. */
    if (ed->pending_len == 0 && key.kind == MAG_KEY_CHAR && key.mods == 0 &&
        key.cp >= '0' && key.cp <= '9') {
        if (key.cp != '0' || ed->count > 0) {
            size_t digit = (size_t)(key.cp - '0');
            if (ed->count < 100000) {
                ed->count = ed->count * 10 + digit;
            }
            return;
        }
    }

    if (ed->pending_len >= MAG_PENDING_MAX) {
        reset_pending(ed);
    }
    ed->pending_keys[ed->pending_len++] = key;

    mag_binding bind;
    mag_km_match m = MAG_KM_NOMATCH;

    /* In Select mode or Operator-pending (d/c/y), check Select keymap first
     * so 'i' ("inside") and 'a' ("around") text objects & which-key work
     * uniformly, then fall back to Normal mode motions. */
    if (ed->mode == MAG_MODE_SELECT || ed->pending_op != MAG_OP_NONE) {
        m = mag_keymap_lookup(ed->keymap, MAG_MODE_SELECT, ed->pending_keys,
                              ed->pending_len, &bind, NULL);
    }
    if (m == MAG_KM_NOMATCH) {
        m = mag_keymap_lookup(ed->keymap, MAG_MODE_NORMAL, ed->pending_keys,
                              ed->pending_len, &bind, NULL);
    }

    if (m == MAG_KM_PREFIX) {
        /* Wait for next key; which-key overlay can query pending_keys now. */
        return;
    }

    if (m == MAG_KM_EXACT || m == MAG_KM_AMBIGUOUS) {
        ed->pending_len = 0;
        if (bind.kind == MAG_BIND_ACTION) {
            execute_action(ed, (mag_action)bind.action_id);
        } else if (bind.kind == MAG_BIND_COMMAND && bind.cmd != NULL) {
            reset_pending(ed);
            (void)mag_editor_exec_command(ed, bind.cmd);
        } else if (bind.kind == MAG_BIND_LUA) {
            reset_pending(ed);
            if (ed->lua_handler != NULL) {
                (void)ed->lua_handler(ed, bind.lua_ref, ed->lua_ctx);
            }
        }
        return;
    }

    /* No match: cancel pending sequence and count. */
    reset_pending(ed);
}

/* --------------------------------------------------------------------------
 * Ex Commands (:w, :q, :wq, :e, :bn, :bp, :bd, :b, :<line>, :noh)
 * -------------------------------------------------------------------------- */

static const char *skip_spaces(const char *s) {
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

static bool is_executable_file(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    return access(path, X_OK) == 0;
}

static bool cmd_in_path(const char *cmd) {
    if (cmd == NULL || cmd[0] == '\0') {
        return false;
    }
    if (strchr(cmd, '/') != NULL) {
        return is_executable_file(cmd);
    }
    const char *path_env = getenv("PATH");
    if (path_env == NULL) {
        return false;
    }
    size_t cmd_len = strlen(cmd);
    const char *p = path_env;
    while (*p != '\0') {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon != NULL ? (size_t)(colon - p) : strlen(p);
        if (dir_len > 0 && dir_len + 1 + cmd_len < 1024) {
            char full[1024];
            memcpy(full, p, dir_len);
            full[dir_len] = '/';
            memcpy(full + dir_len + 1, cmd, cmd_len + 1);
            if (is_executable_file(full)) {
                return true;
            }
        }
        if (colon == NULL) {
            break;
        }
        p = colon + 1;
    }
    return false;
}

mag_status mag_editor_exec_command(mag_editor *ed, const char *cmdline) {
    if (ed == NULL || cmdline == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    const char *p = skip_spaces(cmdline);
    if (*p == ':') {
        p++;
        p = skip_spaces(p);
    }
    if (*p == '\0') {
        return MAG_OK;
    }

    /* :!<shell command> runs an arbitrary shell command and shows output. */
    if (*p == '!') {
        const char *sh = skip_spaces(p + 1);
        if (sh[0] == '\0') {
            mag_editor_set_status(ed, true, "usage: :!<command>");
            return MAG_ERR_INVALID_ARG;
        }
        if (ed->shell_handler == NULL) {
            mag_editor_set_status(ed, true, "shell runner not wired");
            return MAG_ERR_NOT_FOUND;
        }
        return ed->shell_handler(ed, sh, "*shell*", false, ed->shell_ctx);
    }

    /* Numeric command :<line> jumps to 1-based line number. */
    if (isdigit((unsigned char)*p)) {
        char *end = NULL;
        unsigned long line_num = strtoul(p, &end, 10);
        if (end != p && *skip_spaces(end) == '\0') {
            mag_buffer *buf = mag_editor_current_buf(ed);
            if (buf != NULL) {
                size_t total_lines = ec_doc_line_count(buf->doc);
                size_t target = line_num > 0 ? (size_t)(line_num - 1) : 0;
                if (target >= total_lines) {
                    target = total_lines - 1;
                }
                ec_range lr;
                (void)ec_doc_line_range(buf->doc, target, false, &lr);
                set_primary_cursor(ed, lr.start, false, false);
                mag_editor_set_status(ed, false, "line %zu", target + 1);
            }
            return MAG_OK;
        }
    }

    /* Split command token and optional argument. */
    const char *tok_start = p;
    while (*p != '\0' && *p != ' ' && *p != '\t') {
        p++;
    }
    size_t tok_len = (size_t)(p - tok_start);
    char cmd[64];
    if (tok_len >= sizeof(cmd)) {
        mag_editor_set_status(ed, true, "command too long");
        return MAG_ERR_INVALID_ARG;
    }
    memcpy(cmd, tok_start, tok_len);
    cmd[tok_len] = '\0';

    const char *arg = skip_spaces(p);
    mag_buffer *buf = mag_editor_current_buf(ed);

    if (strcmp(cmd, "w") == 0 || strcmp(cmd, "write") == 0) {
        if (buf == NULL) {
            return MAG_ERR_NOT_FOUND;
        }
        mag_status st = (arg[0] != '\0') ? mag_buffer_save_as(buf, arg)
                                         : mag_buffer_save(buf);
        if (st != MAG_OK) {
            mag_editor_set_status(ed, true, "write failed (no path or I/O error)");
            return st;
        }
        mag_editor_set_status(ed, false, "\"%s\" %zuB written",
                              mag_buffer_display_name(buf),
                              ec_doc_byte_len(buf->doc));
        return MAG_OK;
    }

    if (strcmp(cmd, "q") == 0 || strcmp(cmd, "quit") == 0) {
        if (mag_bufmgr_has_dirty(ed->bufmgr)) {
            mag_editor_set_status(ed, true,
                                  "unsaved changes (use :q! to force quit)");
            return MAG_ERR_DIRTY;
        }
        ed->should_quit = true;
        return MAG_OK;
    }

    if (strcmp(cmd, "q!") == 0 || strcmp(cmd, "quit!") == 0) {
        ed->should_quit = true;
        return MAG_OK;
    }

    if (strcmp(cmd, "wq") == 0 || strcmp(cmd, "x") == 0) {
        if (buf != NULL) {
            mag_status st = (arg[0] != '\0') ? mag_buffer_save_as(buf, arg)
                                             : mag_buffer_save(buf);
            if (st != MAG_OK) {
                mag_editor_set_status(ed, true, "write failed");
                return st;
            }
        }
        if (mag_bufmgr_has_dirty(ed->bufmgr)) {
            mag_editor_set_status(ed, true, "other buffers have unsaved changes");
            return MAG_ERR_DIRTY;
        }
        ed->should_quit = true;
        return MAG_OK;
    }

    if (strcmp(cmd, "e") == 0 || strcmp(cmd, "edit") == 0) {
        if (arg[0] == '\0') {
            mag_editor_set_status(ed, true, "usage: :e <path>");
            return MAG_ERR_INVALID_ARG;
        }
        mag_buffer *opened = NULL;
        mag_status st = mag_bufmgr_open(ed->bufmgr, arg, &opened);
        if (st != MAG_OK) {
            mag_editor_set_status(ed, true, "cannot open \"%s\"", arg);
            return st;
        }
        mag_editor_set_status(ed, false, "\"%s\" %zuL",
                              mag_buffer_display_name(opened),
                              ec_doc_line_count(opened->doc));
        return MAG_OK;
    }

    if (strcmp(cmd, "new") == 0 || strcmp(cmd, "enew") == 0) {
        mag_buffer *nb =
            mag_bufmgr_new_empty(ed->bufmgr, arg[0] != '\0' ? arg : NULL, false);
        if (nb == NULL) {
            return MAG_ERR_NOMEM;
        }
        mag_editor_set_status(ed, false, "new buffer %llu",
                              (unsigned long long)nb->id);
        return MAG_OK;
    }

    if (strcmp(cmd, "bn") == 0 || strcmp(cmd, "bnext") == 0) {
        (void)mag_bufmgr_switch_next(ed->bufmgr);
        return MAG_OK;
    }

    if (strcmp(cmd, "bp") == 0 || strcmp(cmd, "bprev") == 0) {
        (void)mag_bufmgr_switch_prev(ed->bufmgr);
        return MAG_OK;
    }

    if (strcmp(cmd, "b") == 0 || strcmp(cmd, "buffer") == 0) {
        if (arg[0] == '\0') {
            mag_editor_set_status(ed, true, "usage: :b <id>");
            return MAG_ERR_INVALID_ARG;
        }
        uint64_t id = (uint64_t)strtoull(arg, NULL, 10);
        mag_status st = mag_bufmgr_switch(ed->bufmgr, id);
        if (st != MAG_OK) {
            mag_editor_set_status(ed, true, "buffer %llu not found",
                                  (unsigned long long)id);
        }
        return st;
    }

    if (strcmp(cmd, "bd") == 0 || strcmp(cmd, "bd!") == 0 ||
        strcmp(cmd, "bdelete") == 0 || strcmp(cmd, "bdelete!") == 0) {
        if (buf == NULL) {
            return MAG_ERR_NOT_FOUND;
        }
        bool force = (cmd[strlen(cmd) - 1] == '!');
        mag_status st = mag_bufmgr_close(ed->bufmgr, buf->id, force);
        if (st == MAG_ERR_DIRTY) {
            mag_editor_set_status(ed, true,
                                  "buffer modified (use :bd! to force close)");
            return st;
        }
        if (mag_bufmgr_count(ed->bufmgr) == 0) {
            (void)mag_bufmgr_new_empty(ed->bufmgr, NULL, false);
        }
        return st;
    }

    if (strcmp(cmd, "noh") == 0 || strcmp(cmd, "nohlsearch") == 0) {
        if (buf != NULL) {
            ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SEARCH);
        }
        return MAG_OK;
    }

    if (strcmp(cmd, "make") == 0) {
        if (ed->shell_handler == NULL) {
            mag_editor_set_status(ed, true, "shell runner not wired");
            return MAG_ERR_NOT_FOUND;
        }
        char full_cmd[MAG_PROMPT_MAX];
        if (arg[0] != '\0') {
            snprintf(full_cmd, sizeof(full_cmd), "make %s", arg);
        } else {
            snprintf(full_cmd, sizeof(full_cmd), "make");
        }
        return ed->shell_handler(ed, full_cmd, "*make*", true, ed->shell_ctx);
    }

    if (strcmp(cmd, "sh") == 0 || strcmp(cmd, "run") == 0) {
        if (arg[0] == '\0') {
            mag_editor_set_status(ed, true, "usage: :sh <command>");
            return MAG_ERR_INVALID_ARG;
        }
        if (ed->shell_handler == NULL) {
            mag_editor_set_status(ed, true, "shell runner not wired");
            return MAG_ERR_NOT_FOUND;
        }
        return ed->shell_handler(ed, arg, "*shell*", false, ed->shell_ctx);
    }

    if (ed->cmd_handler != NULL &&
        ed->cmd_handler(ed, cmd, arg, ed->cmd_ctx)) {
        return MAG_OK;
    }

    /* Allow running any executable in PATH directly (e.g. :cc main.c && ./a.out). */
    if (ed->shell_handler != NULL && cmd_in_path(cmd)) {
        return ed->shell_handler(ed, tok_start, "*shell*", false,
                                 ed->shell_ctx);
    }

    mag_editor_set_status(ed, true, "unknown command: %s", cmd);
    return MAG_ERR_NOT_FOUND;
}

/* --------------------------------------------------------------------------
 * Default Keymaps & Public Lifecycle
 * -------------------------------------------------------------------------- */

void mag_editor_register_default_keymaps(mag_editor *ed) {
    mag_keymap *km = ed->keymap;
    const mag_mode N = MAG_MODE_NORMAL;
    const mag_mode S = MAG_MODE_SELECT;

    /* Basic navigation */
    (void)mag_keymap_bind_action(km, N, "h", MAG_ACT_LEFT, "left");
    (void)mag_keymap_bind_action(km, N, "<Left>", MAG_ACT_LEFT, "left");
    (void)mag_keymap_bind_action(km, N, "j", MAG_ACT_DOWN, "down");
    (void)mag_keymap_bind_action(km, N, "<Down>", MAG_ACT_DOWN, "down");
    (void)mag_keymap_bind_action(km, N, "k", MAG_ACT_UP, "up");
    (void)mag_keymap_bind_action(km, N, "<Up>", MAG_ACT_UP, "up");
    (void)mag_keymap_bind_action(km, N, "l", MAG_ACT_RIGHT, "right");
    (void)mag_keymap_bind_action(km, N, "<Right>", MAG_ACT_RIGHT, "right");

    /* Word & line motions */
    (void)mag_keymap_bind_action(km, N, "w", MAG_ACT_WORD_NEXT, "next word");
    (void)mag_keymap_bind_action(km, N, "b", MAG_ACT_WORD_PREV, "prev word");
    (void)mag_keymap_bind_action(km, N, "e", MAG_ACT_WORD_END, "word end");
    (void)mag_keymap_bind_action(km, N, "W", MAG_ACT_BIGWORD_NEXT, "next WORD");
    (void)mag_keymap_bind_action(km, N, "B", MAG_ACT_BIGWORD_PREV, "prev WORD");
    (void)mag_keymap_bind_action(km, N, "E", MAG_ACT_BIGWORD_END, "WORD end");
    (void)mag_keymap_bind_action(km, N, "{", MAG_ACT_PARA_PREV,
                                 "prev paragraph");
    (void)mag_keymap_bind_action(km, N, "}", MAG_ACT_PARA_NEXT,
                                 "next paragraph");
    (void)mag_keymap_bind_action(km, N, "%", MAG_ACT_MATCH_BRACKET,
                                 "matching bracket");
    (void)mag_keymap_bind_action(km, N, "H", MAG_ACT_VIEW_TOP, "viewport top");
    (void)mag_keymap_bind_action(km, N, "M", MAG_ACT_VIEW_MID,
                                 "viewport middle");
    (void)mag_keymap_bind_action(km, N, "L", MAG_ACT_VIEW_BOT,
                                 "viewport bottom");
    (void)mag_keymap_bind_action(km, N, "*", MAG_ACT_SEARCH_WORD_FWD,
                                 "search word fwd");
    (void)mag_keymap_bind_action(km, N, "#", MAG_ACT_SEARCH_WORD_BWD,
                                 "search word bwd");
    (void)mag_keymap_bind_action(km, N, "0", MAG_ACT_LINE_START, "line start");
    (void)mag_keymap_bind_action(km, N, "<Home>", MAG_ACT_LINE_START, "line start");
    (void)mag_keymap_bind_action(km, N, "^", MAG_ACT_LINE_FIRST_NONBLANK,
                                 "first non-blank");
    (void)mag_keymap_bind_action(km, N, "$", MAG_ACT_LINE_END, "line end");
    (void)mag_keymap_bind_action(km, N, "<End>", MAG_ACT_LINE_END, "line end");
    (void)mag_keymap_bind_action(km, N, "G", MAG_ACT_FILE_END, "file end");

    /* Goto prefix ('g') — ergonomic which-key group */
    (void)mag_keymap_set_group_desc(km, N, "g", "goto");
    (void)mag_keymap_bind_action(km, N, "gh", MAG_ACT_LINE_START, "line start");
    (void)mag_keymap_bind_action(km, N, "gs", MAG_ACT_LINE_FIRST_NONBLANK,
                                 "first non-blank");
    (void)mag_keymap_bind_action(km, N, "gl", MAG_ACT_LINE_END, "line end");
    (void)mag_keymap_bind_action(km, N, "gg", MAG_ACT_FILE_TOP, "file top");
    (void)mag_keymap_bind_action(km, N, "ge", MAG_ACT_FILE_END, "file end");

    /* Inline char find */
    (void)mag_keymap_bind_action(km, N, "f", MAG_ACT_FIND_FWD, "find char");
    (void)mag_keymap_bind_action(km, N, "F", MAG_ACT_FIND_BWD, "find char back");
    (void)mag_keymap_bind_action(km, N, "t", MAG_ACT_TILL_FWD, "till char");
    (void)mag_keymap_bind_action(km, N, "T", MAG_ACT_TILL_BWD, "till char back");
    (void)mag_keymap_bind_action(km, N, ";", MAG_ACT_FIND_REPEAT, "repeat find");
    (void)mag_keymap_bind_action(km, N, ",", MAG_ACT_FIND_REPEAT_REV,
                                 "reverse find");
    (void)mag_keymap_bind_action(km, S, ";", MAG_ACT_COLLAPSE_SEL,
                                 "collapse selection");

    /* Paging */
    (void)mag_keymap_bind_action(km, N, "<C-d>", MAG_ACT_HALF_PAGE_DOWN,
                                 "half page down");
    (void)mag_keymap_bind_action(km, N, "<C-u>", MAG_ACT_HALF_PAGE_UP,
                                 "half page up");
    (void)mag_keymap_bind_action(km, N, "<C-f>", MAG_ACT_PAGE_DOWN, "page down");
    (void)mag_keymap_bind_action(km, N, "<PageDown>", MAG_ACT_PAGE_DOWN,
                                 "page down");
    (void)mag_keymap_bind_action(km, N, "<C-b>", MAG_ACT_PAGE_UP, "page up");
    (void)mag_keymap_bind_action(km, N, "<PageUp>", MAG_ACT_PAGE_UP, "page up");

    /* Insert & ergonomic editing */
    (void)mag_keymap_bind_action(km, N, "i", MAG_ACT_INSERT, "insert");
    (void)mag_keymap_bind_action(km, N, "I", MAG_ACT_INSERT_LINE_START,
                                 "insert at line start");
    (void)mag_keymap_bind_action(km, N, "a", MAG_ACT_APPEND, "append");
    (void)mag_keymap_bind_action(km, N, "A", MAG_ACT_APPEND_LINE_END,
                                 "append at line end");
    (void)mag_keymap_bind_action(km, N, "o", MAG_ACT_OPEN_BELOW,
                                 "open line below");
    (void)mag_keymap_bind_action(km, N, "O", MAG_ACT_OPEN_ABOVE,
                                 "open line above");

    (void)mag_keymap_bind_action(km, N, "u", MAG_ACT_UNDO, "undo");
    (void)mag_keymap_bind_action(km, N, "U", MAG_ACT_REDO, "redo");
    (void)mag_keymap_bind_action(km, N, "<C-r>", MAG_ACT_REDO, "redo");

    (void)mag_keymap_bind_action(km, N, "d", MAG_ACT_OP_DELETE, "delete");
    (void)mag_keymap_bind_action(km, N, "c", MAG_ACT_OP_CHANGE, "change");
    (void)mag_keymap_bind_action(km, N, "y", MAG_ACT_OP_YANK, "yank");
    (void)mag_keymap_bind_action(km, N, "x", MAG_ACT_DELETE_CHAR,
                                 "delete char");
    (void)mag_keymap_bind_action(km, S, "x", MAG_ACT_OP_DELETE,
                                 "delete selection");
    (void)mag_keymap_bind_action(km, N, "<Del>", MAG_ACT_DELETE_CHAR,
                                 "delete char");
    (void)mag_keymap_bind_action(km, N, "D", MAG_ACT_DELETE_TO_EOL,
                                 "delete to EOL");
    (void)mag_keymap_bind_action(km, N, "C", MAG_ACT_CHANGE_TO_EOL,
                                 "change to EOL");
    (void)mag_keymap_bind_action(km, N, "Y", MAG_ACT_YANK_TO_EOL,
                                 "yank to EOL");
    (void)mag_keymap_bind_action(km, N, "p", MAG_ACT_PASTE_AFTER, "paste after");
    (void)mag_keymap_bind_action(km, N, "P", MAG_ACT_PASTE_BEFORE,
                                 "paste before");
    (void)mag_keymap_bind_action(km, N, "J", MAG_ACT_JOIN_LINES, "join lines");
    (void)mag_keymap_bind_action(km, N, "r", MAG_ACT_REPLACE_CHAR,
                                 "replace char");

    /* Selection & first-class multi-cursor */
    (void)mag_keymap_bind_action(km, N, "v", MAG_ACT_SELECT_CHAR,
                                 "select char");
    (void)mag_keymap_bind_action(km, N, "V", MAG_ACT_SELECT_LINE,
                                 "select line");
    (void)mag_keymap_bind_action(km, N, "X", MAG_ACT_EXTEND_LINE,
                                 "select/extend line");
    (void)mag_keymap_bind_action(km, N, "<C-n>", MAG_ACT_MULTI_NEXT,
                                 "add next match cursor");
    (void)mag_keymap_bind_action(km, N, "<M-k>", MAG_ACT_MC_ADD_ABOVE,
                                 "add cursor above");
    (void)mag_keymap_bind_action(km, N, "<C-Up>", MAG_ACT_MC_ADD_ABOVE,
                                 "add cursor above");
    (void)mag_keymap_bind_action(km, N, "<M-j>", MAG_ACT_MC_ADD_BELOW,
                                 "add cursor below");
    (void)mag_keymap_bind_action(km, N, "<C-Down>", MAG_ACT_MC_ADD_BELOW,
                                 "add cursor below");

    /* Discoverable 'm' multicursor which-key group */
    (void)mag_keymap_set_group_desc(km, N, "m", "multicursor");
    (void)mag_keymap_bind_action(km, N, "mk", MAG_ACT_MC_ADD_ABOVE,
                                 "add cursor above");
    (void)mag_keymap_bind_action(km, N, "mj", MAG_ACT_MC_ADD_BELOW,
                                 "add cursor below");
    (void)mag_keymap_bind_action(km, N, "m*", MAG_ACT_MC_ALL_WORD,
                                 "all word matches");
    (void)mag_keymap_bind_action(km, N, "m/", MAG_ACT_MC_ALL_SEARCH,
                                 "all search matches");
    (void)mag_keymap_bind_action(km, N, "mn", MAG_ACT_MC_NEXT_PRIMARY,
                                 "next primary cursor");
    (void)mag_keymap_bind_action(km, N, "mp", MAG_ACT_MC_PREV_PRIMARY,
                                 "prev primary cursor");
    (void)mag_keymap_bind_action(km, N, "m,", MAG_ACT_MC_KEEP_PRIMARY,
                                 "keep only primary");
    (void)mag_keymap_bind_action(km, N, "md", MAG_ACT_MC_REMOVE_PRIMARY,
                                 "drop primary cursor");
    (void)mag_keymap_bind_action(km, N, "mf", MAG_ACT_MC_REMOVE_FIRST,
                                 "drop first cursor");
    (void)mag_keymap_bind_action(km, N, "ml", MAG_ACT_MC_REMOVE_LAST,
                                 "drop last cursor");

    /* Prompts, search & shell pipes */
    (void)mag_keymap_bind_action(km, N, ":", MAG_ACT_PROMPT_COMMAND, "command");
    (void)mag_keymap_bind_action(km, N, "/", MAG_ACT_PROMPT_SEARCH, "search");
    (void)mag_keymap_bind_action(km, N, "n", MAG_ACT_SEARCH_NEXT, "next match");
    (void)mag_keymap_bind_action(km, N, "N", MAG_ACT_SEARCH_PREV, "prev match");
    (void)mag_keymap_bind_action(km, N, "|", MAG_ACT_PROMPT_PIPE_FILTER,
                                 "pipe filter");
    (void)mag_keymap_bind_action(km, N, "!", MAG_ACT_PROMPT_PIPE_INSERT,
                                 "pipe insert");
    (void)mag_keymap_bind_action(km, N, "<M-|>", MAG_ACT_PROMPT_PIPE_RUN,
                                 "pipe run");

    /* Bracket buffer navigation */
    (void)mag_keymap_set_group_desc(km, N, "[", "prev");
    (void)mag_keymap_set_group_desc(km, N, "]", "next");
    (void)mag_keymap_bind_action(km, N, "[b", MAG_ACT_BUF_PREV, "prev buffer");
    (void)mag_keymap_bind_action(km, N, "]b", MAG_ACT_BUF_NEXT, "next buffer");

    /* Text objects under 'i' (inside) and 'a' (around) in Select & operator-pending */
    (void)mag_keymap_set_group_desc(km, S, "i", "inside");
    (void)mag_keymap_set_group_desc(km, S, "a", "around");
    (void)mag_keymap_bind_action(km, S, "iw", MAG_ACT_OBJ_INNER_WORD, "word");
    (void)mag_keymap_bind_action(km, S, "aw", MAG_ACT_OBJ_AROUND_WORD, "word");
    (void)mag_keymap_bind_action(km, S, "iW", MAG_ACT_OBJ_INNER_BIGWORD, "WORD");
    (void)mag_keymap_bind_action(km, S, "aW", MAG_ACT_OBJ_AROUND_BIGWORD, "WORD");
    (void)mag_keymap_bind_action(km, S, "ip", MAG_ACT_OBJ_INNER_PARA,
                                 "paragraph");
    (void)mag_keymap_bind_action(km, S, "ap", MAG_ACT_OBJ_AROUND_PARA,
                                 "paragraph");
    (void)mag_keymap_bind_action(km, S, "i(", MAG_ACT_OBJ_INNER_PAREN,
                                 "( ) parens");
    (void)mag_keymap_bind_action(km, S, "i)", MAG_ACT_OBJ_INNER_PAREN,
                                 "( ) parens");
    (void)mag_keymap_bind_action(km, S, "ib", MAG_ACT_OBJ_INNER_PAREN,
                                 "( ) parens");
    (void)mag_keymap_bind_action(km, S, "a(", MAG_ACT_OBJ_AROUND_PAREN,
                                 "( ) parens");
    (void)mag_keymap_bind_action(km, S, "a)", MAG_ACT_OBJ_AROUND_PAREN,
                                 "( ) parens");
    (void)mag_keymap_bind_action(km, S, "ab", MAG_ACT_OBJ_AROUND_PAREN,
                                 "( ) parens");
    (void)mag_keymap_bind_action(km, S, "i[", MAG_ACT_OBJ_INNER_BRACKET,
                                 "[ ] brackets");
    (void)mag_keymap_bind_action(km, S, "i]", MAG_ACT_OBJ_INNER_BRACKET,
                                 "[ ] brackets");
    (void)mag_keymap_bind_action(km, S, "a[", MAG_ACT_OBJ_AROUND_BRACKET,
                                 "[ ] brackets");
    (void)mag_keymap_bind_action(km, S, "a]", MAG_ACT_OBJ_AROUND_BRACKET,
                                 "[ ] brackets");
    (void)mag_keymap_bind_action(km, S, "i{", MAG_ACT_OBJ_INNER_BRACE,
                                 "{ } braces");
    (void)mag_keymap_bind_action(km, S, "i}", MAG_ACT_OBJ_INNER_BRACE,
                                 "{ } braces");
    (void)mag_keymap_bind_action(km, S, "iB", MAG_ACT_OBJ_INNER_BRACE,
                                 "{ } braces");
    (void)mag_keymap_bind_action(km, S, "a{", MAG_ACT_OBJ_AROUND_BRACE,
                                 "{ } braces");
    (void)mag_keymap_bind_action(km, S, "a}", MAG_ACT_OBJ_AROUND_BRACE,
                                 "{ } braces");
    (void)mag_keymap_bind_action(km, S, "aB", MAG_ACT_OBJ_AROUND_BRACE,
                                 "{ } braces");
    (void)mag_keymap_bind_action(km, S, "i<lt>", MAG_ACT_OBJ_INNER_ANGLE,
                                 "< > angle");
    (void)mag_keymap_bind_action(km, S, "i>", MAG_ACT_OBJ_INNER_ANGLE,
                                 "< > angle");
    (void)mag_keymap_bind_action(km, S, "a<lt>", MAG_ACT_OBJ_AROUND_ANGLE,
                                 "< > angle");
    (void)mag_keymap_bind_action(km, S, "a>", MAG_ACT_OBJ_AROUND_ANGLE,
                                 "< > angle");
    (void)mag_keymap_bind_action(km, S, "i\"", MAG_ACT_OBJ_INNER_DQUOTE,
                                 "\" \" quotes");
    (void)mag_keymap_bind_action(km, S, "a\"", MAG_ACT_OBJ_AROUND_DQUOTE,
                                 "\" \" quotes");
    (void)mag_keymap_bind_action(km, S, "i'", MAG_ACT_OBJ_INNER_SQUOTE,
                                 "' ' quotes");
    (void)mag_keymap_bind_action(km, S, "a'", MAG_ACT_OBJ_AROUND_SQUOTE,
                                 "' ' quotes");
    (void)mag_keymap_bind_action(km, S, "i`", MAG_ACT_OBJ_INNER_BQUOTE,
                                 "` ` backticks");
    (void)mag_keymap_bind_action(km, S, "a`", MAG_ACT_OBJ_AROUND_BQUOTE,
                                 "` ` backticks");

    /* Ergonomic Space leader hub */
    (void)mag_keymap_set_group_desc(km, N, "<Space>", "leader");
    (void)mag_keymap_bind_action(km, N, "<Space>f", MAG_ACT_NAV_FILES,
                                 "find files");
    (void)mag_keymap_bind_action(km, N, "<Space>/", MAG_ACT_NAV_GREP,
                                 "live grep");
    (void)mag_keymap_bind_action(km, N, "<Space>b", MAG_ACT_NAV_BUFFERS,
                                 "buffers");
    (void)mag_keymap_bind_action(km, N, "<Space><Space>", MAG_ACT_BUF_ALT,
                                 "alternate buffer");
    (void)mag_keymap_bind_command(km, N, "<Space>w", "w", "save buffer");
    (void)mag_keymap_bind_command(km, N, "<Space>q", "q", "quit");
}

static void editor_dispatch_event(mag_editor *ed, mag_event_kind kind,
                                  uint64_t buf_id, const ec_edit_delta *delta,
                                  mag_mode prev_mode) {
    if (ed == NULL) {
        return;
    }
    if (ed->syntax_handler != NULL) {
        ed->syntax_handler(ed, kind, buf_id, delta, prev_mode, ed->syntax_ctx);
    }
    if (ed->event_handler != NULL) {
        ed->event_handler(ed, kind, buf_id, delta, prev_mode, ed->event_ctx);
    }
}

static void editor_buf_doc_change_hook(mag_buffer *buf,
                                       const ec_edit_delta *delta, void *ctx) {
    mag_editor *ed = (mag_editor *)ctx;
    if (ed != NULL && buf != NULL) {
        editor_dispatch_event(ed, MAG_EVT_BUF_CHANGE, buf->id, delta, ed->mode);
    }
}

static void editor_buf_open_hook(mag_buffer *buf, void *ctx) {
    mag_editor *ed = (mag_editor *)ctx;
    if (ed != NULL && buf != NULL) {
        editor_dispatch_event(ed, MAG_EVT_BUF_OPEN, buf->id, NULL, ed->mode);
    }
}

static void editor_buf_save_hook(mag_buffer *buf, void *ctx) {
    mag_editor *ed = (mag_editor *)ctx;
    if (ed != NULL && buf != NULL) {
        editor_dispatch_event(ed, MAG_EVT_BUF_SAVE, buf->id, NULL, ed->mode);
    }
}

mag_status mag_editor_show_popup(mag_editor *ed, const char *title,
                                 const char *const *lines, size_t line_count) {
    if (ed == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    mag_editor_close_popup(ed);
    if (lines == NULL || line_count == 0) {
        return MAG_OK;
    }
    char **copy = (char **)calloc(line_count, sizeof(*copy));
    if (copy == NULL) {
        return MAG_ERR_NOMEM;
    }
    for (size_t i = 0; i < line_count; i++) {
        const char *src = lines[i] != NULL ? lines[i] : "";
        size_t len = strlen(src);
        copy[i] = (char *)malloc(len + 1);
        if (copy[i] == NULL) {
            for (size_t j = 0; j < i; j++) {
                free(copy[j]);
            }
            free(copy);
            return MAG_ERR_NOMEM;
        }
        memcpy(copy[i], src, len + 1);
    }
    snprintf(ed->popup_title, sizeof(ed->popup_title), "%s",
             (title != NULL && title[0] != '\0') ? title : "info");
    ed->popup_lines = copy;
    ed->popup_line_count = line_count;
    ed->popup_visible = true;
    return MAG_OK;
}

void mag_editor_close_popup(mag_editor *ed) {
    if (ed == NULL) {
        return;
    }
    for (size_t i = 0; i < ed->popup_line_count; i++) {
        free(ed->popup_lines[i]);
    }
    free(ed->popup_lines);
    ed->popup_lines = NULL;
    ed->popup_line_count = 0;
    ed->popup_title[0] = '\0';
    ed->popup_visible = false;
}

mag_editor *mag_editor_create(size_t view_width, size_t view_height) {
    mag_editor *ed = (mag_editor *)calloc(1, sizeof(*ed));
    if (ed == NULL) {
        return NULL;
    }

    ed->bufmgr = mag_bufmgr_create(view_width, view_height);
    ed->keymap = mag_keymap_create();
    if (ed->bufmgr == NULL || ed->keymap == NULL) {
        mag_editor_destroy(ed);
        return NULL;
    }

    ed->bufmgr->on_doc_change = editor_buf_doc_change_hook;
    ed->bufmgr->on_buf_open = editor_buf_open_hook;
    ed->bufmgr->on_buf_save = editor_buf_save_hook;
    ed->bufmgr->hook_ctx = ed;

    if (mag_bufmgr_new_empty(ed->bufmgr, NULL, false) == NULL) {
        mag_editor_destroy(ed);
        return NULL;
    }

    ed->mode = MAG_MODE_NORMAL;
    mag_editor_register_default_keymaps(ed);
    return ed;
}

void mag_editor_destroy(mag_editor *ed) {
    if (ed == NULL) {
        return;
    }
    if (ed->bufmgr != NULL) {
        ed->bufmgr->on_doc_change = NULL;
        ed->bufmgr->on_buf_open = NULL;
        ed->bufmgr->on_buf_save = NULL;
        ed->bufmgr->hook_ctx = NULL;
    }
    if (ed->picker_cleanup != NULL) {
        ed->picker_cleanup(ed->picker_ctx);
        ed->picker_cleanup = NULL;
        ed->picker_key_handler = NULL;
        ed->picker_ctx = NULL;
        ed->picker_active = false;
    }
    mag_editor_close_popup(ed);
    mag_bufmgr_destroy(ed->bufmgr);
    mag_keymap_destroy(ed->keymap);
    free(ed->reg_data);
    free(ed->search_query);
    free(ed);
}

mag_buffer *mag_editor_current_buf(const mag_editor *ed) {
    return ed != NULL ? mag_bufmgr_current(ed->bufmgr) : NULL;
}

void mag_editor_set_status(mag_editor *ed, bool is_error, const char *fmt,
                           ...) {
    if (ed == NULL || fmt == NULL) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(ed->status_msg, sizeof(ed->status_msg), fmt, ap);
    va_end(ap);
    ed->status_is_error = is_error;
}

void mag_editor_handle_key(mag_editor *ed, mag_key key) {
    if (ed == NULL || key.kind == MAG_KEY_NONE) {
        return;
    }
    mag_mode prev_mode = ed->mode;
    mag_buffer *prev_buf = mag_editor_current_buf(ed);
    uint64_t prev_buf_id = prev_buf != NULL ? prev_buf->id : 0;
    size_t prev_head =
        prev_buf != NULL
            ? ec_sel_get(prev_buf->sel, ec_sel_primary_index(prev_buf->sel))
                  .head
            : 0;

    if (ed->picker_active && ed->picker_key_handler != NULL) {
        (void)ed->picker_key_handler(ed, key, ed->picker_ctx);
    } else if (ed->mode == MAG_MODE_INSERT) {
        handle_insert_key(ed, key);
    } else if (ed->mode == MAG_MODE_COMMAND) {
        handle_command_key(ed, key);
    } else {
        handle_modal_key(ed, key);
    }

    if (ed->event_handler != NULL || ed->syntax_handler != NULL) {
        mag_buffer *cur_buf = mag_editor_current_buf(ed);
        uint64_t cur_buf_id = cur_buf != NULL ? cur_buf->id : 0;
        if (ed->mode != prev_mode) {
            editor_dispatch_event(ed, MAG_EVT_MODE_CHANGE, cur_buf_id, NULL,
                                  prev_mode);
        }
        size_t cur_head =
            cur_buf != NULL
                ? ec_sel_get(cur_buf->sel, ec_sel_primary_index(cur_buf->sel))
                      .head
                : 0;
        if (cur_buf_id != prev_buf_id || cur_head != prev_head) {
            editor_dispatch_event(ed, MAG_EVT_CURSOR_MOVE, cur_buf_id, NULL,
                                  ed->mode);
        }
    }
}

mag_status mag_editor_feed_keys(mag_editor *ed, const char *seq) {
    if (ed == NULL || seq == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    if (seq[0] == '\0') {
        return MAG_OK;
    }
    size_t cap = strlen(seq) + 1;
    mag_key *keys = (mag_key *)calloc(cap, sizeof(*keys));
    if (keys == NULL) {
        return MAG_ERR_NOMEM;
    }
    size_t len = 0;
    mag_status st = mag_key_parse_seq(seq, keys, cap, &len);
    if (st == MAG_OK) {
        for (size_t i = 0; i < len; i++) {
            mag_editor_handle_key(ed, keys[i]);
        }
    }
    free(keys);
    return st;
}

size_t mag_editor_which_key(const mag_editor *ed,
                            mag_which_key_entry *out_entries, size_t cap,
                            const char **out_title) {
    if (out_title != NULL) {
        *out_title = NULL;
    }
    if (ed == NULL || ed->pending_len == 0) {
        return 0;
    }
    if (ed->mode == MAG_MODE_SELECT || ed->pending_op != MAG_OP_NONE) {
        const char *stitle = NULL;
        size_t scnt = mag_keymap_which_key(ed->keymap, MAG_MODE_SELECT,
                                           ed->pending_keys, ed->pending_len,
                                           out_entries, cap);
        if (scnt > 0) {
            (void)mag_keymap_lookup(ed->keymap, MAG_MODE_SELECT,
                                    ed->pending_keys, ed->pending_len, NULL,
                                    &stitle);
            if (out_title != NULL) {
                *out_title = stitle;
            }
            return scnt;
        }
    }
    const char *title = NULL;
    (void)mag_keymap_lookup(ed->keymap, MAG_MODE_NORMAL, ed->pending_keys,
                            ed->pending_len, NULL, &title);
    if (out_title != NULL) {
        *out_title = title;
    }
    return mag_keymap_which_key(ed->keymap, MAG_MODE_NORMAL, ed->pending_keys,
                                ed->pending_len, out_entries, cap);
}
