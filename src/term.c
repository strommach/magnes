#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#elif !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE
#endif

#include "term.h"

#include "editcore.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static volatile sig_atomic_t mag_sigwinch_flag = 0;

static void mag_handle_sigwinch(int sig) {
    (void)sig;
    mag_sigwinch_flag = 1;
}

/* --------------------------------------------------------------------------
 * Color, Style & String Buffer Helpers
 * -------------------------------------------------------------------------- */

mag_rgb mag_rgb_none(void) {
    mag_rgb c;
    c.r = 0;
    c.g = 0;
    c.b = 0;
    c.is_set = false;
    return c;
}

mag_rgb mag_rgb_make(uint8_t r, uint8_t g, uint8_t b) {
    mag_rgb c;
    c.r = r;
    c.g = g;
    c.b = b;
    c.is_set = true;
    return c;
}

mag_style mag_style_default(void) {
    mag_style s;
    s.fg = mag_rgb_none();
    s.bg = mag_rgb_none();
    s.attrs = 0;
    return s;
}

mag_style mag_style_make(mag_rgb fg, mag_rgb bg, uint8_t attrs) {
    mag_style s;
    s.fg = fg;
    s.bg = bg;
    s.attrs = attrs;
    return s;
}

static bool rgb_equal(mag_rgb a, mag_rgb b) {
    if (a.is_set != b.is_set) {
        return false;
    }
    if (!a.is_set) {
        return true;
    }
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

static bool style_equal(mag_style a, mag_style b) {
    return a.attrs == b.attrs && rgb_equal(a.fg, b.fg) && rgb_equal(a.bg, b.bg);
}

static bool cell_equal(mag_cell a, mag_cell b) {
    return a.cp == b.cp && style_equal(a.style, b.style);
}

void mag_strbuf_init(mag_strbuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void mag_strbuf_free(mag_strbuf *sb) {
    if (sb == NULL) {
        return;
    }
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void mag_strbuf_clear(mag_strbuf *sb) {
    if (sb != NULL) {
        sb->len = 0;
        if (sb->data != NULL) {
            sb->data[0] = '\0';
        }
    }
}

static mag_status strbuf_reserve(mag_strbuf *sb, size_t extra) {
    size_t needed = sb->len + extra + 1;
    if (needed <= sb->cap) {
        return MAG_OK;
    }
    size_t next_cap = sb->cap == 0 ? 4096 : sb->cap;
    while (next_cap < needed) {
        next_cap *= 2;
    }
    char *next = (char *)realloc(sb->data, next_cap);
    if (next == NULL) {
        return MAG_ERR_NOMEM;
    }
    sb->data = next;
    sb->cap = next_cap;
    return MAG_OK;
}

mag_status mag_strbuf_append(mag_strbuf *sb, const char *data, size_t len) {
    if (sb == NULL || (data == NULL && len > 0)) {
        return MAG_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return MAG_OK;
    }
    mag_status st = strbuf_reserve(sb, len);
    if (st != MAG_OK) {
        return st;
    }
    memcpy(sb->data + sb->len, data, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
    return MAG_OK;
}

mag_status mag_strbuf_append_str(mag_strbuf *sb, const char *s) {
    if (s == NULL) {
        return MAG_OK;
    }
    return mag_strbuf_append(sb, s, strlen(s));
}

mag_status mag_strbuf_append_fmt(mag_strbuf *sb, const char *fmt, ...) {
    char stack_buf[128];
    va_list ap;
    va_start(ap, fmt);
    int needed = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    if (needed < 0) {
        return MAG_ERR_INVALID_ARG;
    }
    if ((size_t)needed < sizeof(stack_buf)) {
        return mag_strbuf_append(sb, stack_buf, (size_t)needed);
    }
    char *heap_buf = (char *)malloc((size_t)needed + 1);
    if (heap_buf == NULL) {
        return MAG_ERR_NOMEM;
    }
    va_start(ap, fmt);
    (void)vsnprintf(heap_buf, (size_t)needed + 1, fmt, ap);
    va_end(ap);
    mag_status st = mag_strbuf_append(sb, heap_buf, (size_t)needed);
    free(heap_buf);
    return st;
}

/* --------------------------------------------------------------------------
 * Double-Buffered Cell Screen & ANSI Diff Serializer
 * -------------------------------------------------------------------------- */

static void fill_cells(mag_cell *cells, size_t count, mag_style style) {
    for (size_t i = 0; i < count; i++) {
        cells[i].cp = ' ';
        cells[i].style = style;
    }
}

mag_screen *mag_screen_create(size_t width, size_t height) {
    mag_screen *scr = (mag_screen *)calloc(1, sizeof(*scr));
    if (scr == NULL) {
        return NULL;
    }
    scr->cursor_visible = true;
    scr->cursor_shape = MAG_CURSOR_BLOCK;
    scr->last_cursor_shape = (mag_cursor_shape)0;
    if (mag_screen_resize(scr, width > 0 ? width : 80,
                          height > 0 ? height : 24) != MAG_OK) {
        free(scr);
        return NULL;
    }
    return scr;
}

void mag_screen_destroy(mag_screen *scr) {
    if (scr == NULL) {
        return;
    }
    free(scr->front);
    free(scr->back);
    free(scr);
}

mag_status mag_screen_resize(mag_screen *scr, size_t width, size_t height) {
    if (scr == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    if (width == 0) {
        width = 1;
    }
    if (height == 0) {
        height = 1;
    }
    size_t total = width * height;
    mag_cell *new_front = (mag_cell *)calloc(total, sizeof(*new_front));
    mag_cell *new_back = (mag_cell *)calloc(total, sizeof(*new_back));
    if (new_front == NULL || new_back == NULL) {
        free(new_front);
        free(new_back);
        return MAG_ERR_NOMEM;
    }

    mag_style def = mag_style_default();
    fill_cells(new_front, total, def);
    fill_cells(new_back, total, def);

    free(scr->front);
    free(scr->back);
    scr->front = new_front;
    scr->back = new_back;
    scr->width = width;
    scr->height = height;
    scr->force_full_redraw = true;
    return MAG_OK;
}

void mag_screen_clear(mag_screen *scr, mag_style style) {
    if (scr == NULL) {
        return;
    }
    fill_cells(scr->back, scr->width * scr->height, style);
}

void mag_screen_clear_row(mag_screen *scr, size_t row, mag_style style) {
    if (scr == NULL || row >= scr->height) {
        return;
    }
    fill_cells(scr->back + row * scr->width, scr->width, style);
}

void mag_screen_put_cell(mag_screen *scr, size_t row, size_t col, uint32_t cp,
                         mag_style style) {
    if (scr == NULL || row >= scr->height || col >= scr->width) {
        return;
    }
    if (cp < 0x20 || cp == 0x7f) {
        cp = ' ';
    }
    mag_cell *c = &scr->back[row * scr->width + col];
    c->cp = cp;
    c->style = style;
}

size_t mag_screen_put_str(mag_screen *scr, size_t row, size_t col,
                          size_t max_cols, const char *utf8, mag_style style) {
    if (scr == NULL || utf8 == NULL || row >= scr->height ||
        col >= scr->width || max_cols == 0) {
        return 0;
    }
    size_t len = strlen(utf8);
    size_t pos = 0;
    size_t written = 0;
    size_t limit = scr->width - col;
    if (max_cols < limit) {
        limit = max_cols;
    }

    while (pos < len && written < limit) {
        uint32_t cp = 0;
        size_t step = ec_utf8_decode(utf8 + pos, len - pos, &cp);
        if (step == 0) {
            break;
        }
        mag_screen_put_cell(scr, row, col + written, cp, style);
        pos += step;
        written++;
    }
    return written;
}

void mag_screen_set_cursor(mag_screen *scr, size_t row, size_t col,
                           bool visible, mag_cursor_shape shape) {
    if (scr == NULL) {
        return;
    }
    scr->cursor_row = row < scr->height ? row : scr->height - 1;
    scr->cursor_col = col < scr->width ? col : scr->width - 1;
    scr->cursor_visible = visible;
    scr->cursor_shape = shape;
}

const mag_cell *mag_screen_get_back(const mag_screen *scr, size_t row,
                                    size_t col) {
    if (scr == NULL || row >= scr->height || col >= scr->width) {
        return NULL;
    }
    return &scr->back[row * scr->width + col];
}

static mag_status emit_style(mag_strbuf *out, mag_style s) {
    mag_status st = mag_strbuf_append_str(out, "\x1b[0");
    if (st != MAG_OK) {
        return st;
    }
    if (s.attrs & MAG_ATTR_BOLD) {
        st = mag_strbuf_append_str(out, ";1");
    }
    if (st == MAG_OK && (s.attrs & MAG_ATTR_DIM)) {
        st = mag_strbuf_append_str(out, ";2");
    }
    if (st == MAG_OK && (s.attrs & MAG_ATTR_ITALIC)) {
        st = mag_strbuf_append_str(out, ";3");
    }
    if (st == MAG_OK && (s.attrs & MAG_ATTR_UNDERLINE)) {
        st = mag_strbuf_append_str(out, ";4");
    }
    if (st == MAG_OK && (s.attrs & MAG_ATTR_REVERSE)) {
        st = mag_strbuf_append_str(out, ";7");
    }
    if (st == MAG_OK && s.fg.is_set) {
        st = mag_strbuf_append_fmt(out, ";38;2;%u;%u;%u", (unsigned)s.fg.r,
                                   (unsigned)s.fg.g, (unsigned)s.fg.b);
    }
    if (st == MAG_OK && s.bg.is_set) {
        st = mag_strbuf_append_fmt(out, ";48;2;%u;%u;%u", (unsigned)s.bg.r,
                                   (unsigned)s.bg.g, (unsigned)s.bg.b);
    }
    if (st == MAG_OK) {
        st = mag_strbuf_append_str(out, "m");
    }
    return st;
}

mag_status mag_screen_render_diff(mag_screen *scr, mag_strbuf *out) {
    if (scr == NULL || out == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    mag_strbuf_clear(out);

    /* Begin synchronized update + hide cursor during paint. */
    mag_status st = mag_strbuf_append_str(out, "\x1b[?2026h\x1b[?25l");
    if (st != MAG_OK) {
        return st;
    }

    if (scr->force_full_redraw) {
        st = mag_strbuf_append_str(out, "\x1b[0m\x1b[2J");
        if (st != MAG_OK) {
            return st;
        }
    }

    bool have_style = false;
    mag_style cur_style = mag_style_default();
    size_t cur_row = (size_t)-1;
    size_t cur_col = (size_t)-1;

    for (size_t r = 0; r < scr->height; r++) {
        for (size_t c = 0; c < scr->width; c++) {
            size_t idx = r * scr->width + c;
            mag_cell next = scr->back[idx];
            if (!scr->force_full_redraw && cell_equal(scr->front[idx], next)) {
                continue;
            }

            if (cur_row != r || cur_col != c) {
                st = mag_strbuf_append_fmt(out, "\x1b[%zu;%zuH", r + 1, c + 1);
                if (st != MAG_OK) {
                    return st;
                }
                cur_row = r;
                cur_col = c;
            }

            if (!have_style || !style_equal(cur_style, next.style)) {
                st = emit_style(out, next.style);
                if (st != MAG_OK) {
                    return st;
                }
                cur_style = next.style;
                have_style = true;
            }

            char utf8[4];
            size_t ulen = ec_utf8_encode(next.cp, utf8);
            if (ulen == 0) {
                utf8[0] = ' ';
                ulen = 1;
            }
            st = mag_strbuf_append(out, utf8, ulen);
            if (st != MAG_OK) {
                return st;
            }
            scr->front[idx] = next;
            cur_col++;
        }
    }

    st = mag_strbuf_append_str(out, "\x1b[0m");
    if (st != MAG_OK) {
        return st;
    }

    if (scr->cursor_shape != scr->last_cursor_shape) {
        st = mag_strbuf_append_fmt(out, "\x1b[%d q", (int)scr->cursor_shape);
        if (st != MAG_OK) {
            return st;
        }
        scr->last_cursor_shape = scr->cursor_shape;
    }

    if (scr->cursor_visible) {
        st = mag_strbuf_append_fmt(out, "\x1b[%zu;%zuH\x1b[?25h",
                                   scr->cursor_row + 1, scr->cursor_col + 1);
        if (st != MAG_OK) {
            return st;
        }
    }

    /* End synchronized update. */
    st = mag_strbuf_append_str(out, "\x1b[?2026l");
    if (st != MAG_OK) {
        return st;
    }

    scr->force_full_redraw = false;
    return MAG_OK;
}

/* --------------------------------------------------------------------------
 * Pure VT100 / UTF-8 / CSI / SS3 / Alt Input Decoder
 * -------------------------------------------------------------------------- */

static uint8_t decode_xterm_mods(int mod_param) {
    if (mod_param <= 1) {
        return 0;
    }
    unsigned int bits = (unsigned int)(mod_param - 1);
    uint8_t mods = 0;
    if (bits & 1u) {
        mods |= MAG_MOD_SHIFT;
    }
    if (bits & 2u) {
        mods |= MAG_MOD_ALT;
    }
    if (bits & 4u) {
        mods |= MAG_MOD_CTRL;
    }
    return mods;
}

static bool decode_csi(const unsigned char *buf, size_t len, mag_key *out_key,
                       size_t *out_consumed) {
    /* buf[0] == 0x1b, buf[1] == '[' */
    size_t i = 2;
    while (i < len && buf[i] >= 0x20 && buf[i] <= 0x3f) {
        i++;
    }
    if (i >= len) {
        return false; /* incomplete CSI */
    }
    if (buf[i] < 0x40 || buf[i] > 0x7e) {
        *out_key = mag_key_special(MAG_KEY_ESC, 0);
        *out_consumed = 1;
        return true;
    }

    unsigned char final = buf[i];
    size_t consumed = i + 1;

    int params[4] = {0, 0, 0, 0};
    int pcount = 0;
    size_t p = 2;
    while (p < i && pcount < 4) {
        if (buf[p] >= '0' && buf[p] <= '9') {
            int val = 0;
            while (p < i && buf[p] >= '0' && buf[p] <= '9') {
                val = val * 10 + (int)(buf[p] - '0');
                p++;
            }
            params[pcount++] = val;
        }
        if (p < i && buf[p] == ';') {
            p++;
        } else if (p < i) {
            p++;
        }
    }

    uint8_t mods = pcount >= 2 ? decode_xterm_mods(params[1]) : 0;
    mag_key_kind kind = MAG_KEY_NONE;

    switch (final) {
    case 'A':
        kind = MAG_KEY_UP;
        break;
    case 'B':
        kind = MAG_KEY_DOWN;
        break;
    case 'C':
        kind = MAG_KEY_RIGHT;
        break;
    case 'D':
        kind = MAG_KEY_LEFT;
        break;
    case 'H':
        kind = MAG_KEY_HOME;
        break;
    case 'F':
        kind = MAG_KEY_END;
        break;
    case 'Z':
        kind = MAG_KEY_TAB;
        mods |= MAG_MOD_SHIFT;
        break;
    case '~':
        switch (params[0]) {
        case 1:
        case 7:
            kind = MAG_KEY_HOME;
            break;
        case 3:
            kind = MAG_KEY_DELETE;
            break;
        case 4:
        case 8:
            kind = MAG_KEY_END;
            break;
        case 5:
            kind = MAG_KEY_PAGE_UP;
            break;
        case 6:
            kind = MAG_KEY_PAGE_DOWN;
            break;
        default:
            kind = MAG_KEY_NONE;
            break;
        }
        break;
    default:
        kind = MAG_KEY_NONE;
        break;
    }

    *out_key = mag_key_special(kind, mods);
    *out_consumed = consumed;
    return true;
}

bool mag_term_decode_key(const unsigned char *buf, size_t len, bool esc_timeout,
                         mag_key *out_key, size_t *out_consumed) {
    if (buf == NULL || len == 0 || out_key == NULL || out_consumed == NULL) {
        return false;
    }

    unsigned char b0 = buf[0];

    if (b0 == 0x1b) {
        if (len == 1) {
            if (!esc_timeout) {
                return false;
            }
            *out_key = mag_key_special(MAG_KEY_ESC, 0);
            *out_consumed = 1;
            return true;
        }
        if (buf[1] == '[') {
            return decode_csi(buf, len, out_key, out_consumed);
        }
        if (buf[1] == 'O') {
            if (len < 3) {
                if (!esc_timeout) {
                    return false;
                }
                *out_key = mag_key_char('O', MAG_MOD_ALT);
                *out_consumed = 2;
                return true;
            }
            mag_key_kind kind = MAG_KEY_NONE;
            switch (buf[2]) {
            case 'A':
                kind = MAG_KEY_UP;
                break;
            case 'B':
                kind = MAG_KEY_DOWN;
                break;
            case 'C':
                kind = MAG_KEY_RIGHT;
                break;
            case 'D':
                kind = MAG_KEY_LEFT;
                break;
            case 'H':
                kind = MAG_KEY_HOME;
                break;
            case 'F':
                kind = MAG_KEY_END;
                break;
            default:
                break;
            }
            *out_key = mag_key_special(kind, 0);
            *out_consumed = 3;
            return true;
        }

        /* Alt/Meta-prefixed key (e.g. ESC | -> <M-|>, ESC x -> <M-x>). */
        mag_key inner;
        size_t inner_used = 0;
        if (mag_term_decode_key(buf + 1, len - 1, true, &inner, &inner_used)) {
            inner.mods |= MAG_MOD_ALT;
            *out_key = inner;
            *out_consumed = 1 + inner_used;
            return true;
        }
        return false;
    }

    if (b0 == '\r' || b0 == '\n') {
        *out_key = mag_key_special(MAG_KEY_ENTER, 0);
        *out_consumed = 1;
        return true;
    }
    if (b0 == '\t') {
        *out_key = mag_key_special(MAG_KEY_TAB, 0);
        *out_consumed = 1;
        return true;
    }
    if (b0 == 0x7f || b0 == 0x08) {
        *out_key = mag_key_special(MAG_KEY_BACKSPACE, 0);
        *out_consumed = 1;
        return true;
    }
    if (b0 == 0x00) {
        *out_key = mag_key_char(' ', MAG_MOD_CTRL);
        *out_consumed = 1;
        return true;
    }
    if (b0 >= 0x01 && b0 <= 0x1a) {
        *out_key = mag_key_char((uint32_t)('a' + (b0 - 1)), MAG_MOD_CTRL);
        *out_consumed = 1;
        return true;
    }

    size_t expected = ec_utf8_char_len(b0);
    if (expected == 0) {
        *out_key = mag_key_char(0xFFFDu, 0);
        *out_consumed = 1;
        return true;
    }
    if (len < expected) {
        if (!esc_timeout) {
            return false;
        }
        *out_key = mag_key_char(0xFFFDu, 0);
        *out_consumed = 1;
        return true;
    }

    uint32_t cp = 0;
    size_t step = ec_utf8_decode((const char *)buf, len, &cp);
    *out_key = mag_key_char(cp, 0);
    *out_consumed = step > 0 ? step : 1;
    return true;
}

/* --------------------------------------------------------------------------
 * POSIX Raw Terminal Driver
 * -------------------------------------------------------------------------- */

struct mag_term {
    struct termios orig_termios;
    bool active;
    bool suspended;
    unsigned char in_buf[256];
    size_t in_len;
    mag_strbuf out_buf;
};

static mag_status term_write_all(int fd, const char *data, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return MAG_ERR_IO;
        }
        written += (size_t)n;
    }
    return MAG_OK;
}

static mag_status enable_raw_mode(mag_term *term) {
    struct termios raw = term->orig_termios;
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= ~(tcflag_t)(OPOST);
    raw.c_cflag |= (tcflag_t)(CS8);
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
        return MAG_ERR_IO;
    }
    return MAG_OK;
}

mag_term *mag_term_create(void) {
    mag_term *term = (mag_term *)calloc(1, sizeof(*term));
    if (term == NULL) {
        return NULL;
    }
    mag_strbuf_init(&term->out_buf);
    return term;
}

void mag_term_destroy(mag_term *term) {
    if (term == NULL) {
        return;
    }
    mag_term_leave(term);
    mag_strbuf_free(&term->out_buf);
    free(term);
}

mag_status mag_term_enter(mag_term *term) {
    if (term == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    if (term->active) {
        return MAG_OK;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return MAG_ERR_IO;
    }
    if (tcgetattr(STDIN_FILENO, &term->orig_termios) != 0) {
        return MAG_ERR_IO;
    }
    mag_status st = enable_raw_mode(term);
    if (st != MAG_OK) {
        return st;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = mag_handle_sigwinch;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGWINCH, &sa, NULL);

    /* Enter alternate screen buffer and clear. */
    const char enter_seq[] = "\x1b[?1049h\x1b[2J\x1b[H";
    st = term_write_all(STDOUT_FILENO, enter_seq, sizeof(enter_seq) - 1);
    if (st != MAG_OK) {
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &term->orig_termios);
        return st;
    }

    term->active = true;
    term->suspended = false;
    return MAG_OK;
}

void mag_term_leave(mag_term *term) {
    if (term == NULL || !term->active) {
        return;
    }
    const char leave_seq[] = "\x1b[0m\x1b[0 q\x1b[?25h\x1b[?1049l";
    (void)term_write_all(STDOUT_FILENO, leave_seq, sizeof(leave_seq) - 1);
    (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &term->orig_termios);
    term->active = false;
    term->suspended = false;
}

mag_status mag_term_suspend(mag_term *term) {
    if (term == NULL || !term->active || term->suspended) {
        return MAG_OK;
    }
    const char leave_seq[] = "\x1b[0m\x1b[0 q\x1b[?25h\x1b[?1049l";
    (void)term_write_all(STDOUT_FILENO, leave_seq, sizeof(leave_seq) - 1);
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &term->orig_termios) != 0) {
        return MAG_ERR_IO;
    }
    term->suspended = true;
    return MAG_OK;
}

mag_status mag_term_resume(mag_term *term) {
    if (term == NULL || !term->active || !term->suspended) {
        return MAG_OK;
    }
    mag_status st = enable_raw_mode(term);
    if (st != MAG_OK) {
        return st;
    }
    const char enter_seq[] = "\x1b[?1049h\x1b[2J\x1b[H";
    st = term_write_all(STDOUT_FILENO, enter_seq, sizeof(enter_seq) - 1);
    if (st != MAG_OK) {
        return st;
    }
    term->suspended = false;
    term->in_len = 0;
    return MAG_OK;
}

mag_status mag_term_get_size(const mag_term *term, size_t *out_width,
                             size_t *out_height) {
    (void)term;
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 ||
        ws.ws_row == 0) {
        if (out_width != NULL) {
            *out_width = 80;
        }
        if (out_height != NULL) {
            *out_height = 24;
        }
        return MAG_ERR_IO;
    }
    if (out_width != NULL) {
        *out_width = (size_t)ws.ws_col;
    }
    if (out_height != NULL) {
        *out_height = (size_t)ws.ws_row;
    }
    return MAG_OK;
}

mag_status mag_term_flush(mag_term *term, mag_screen *scr) {
    if (term == NULL || scr == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    mag_status st = mag_screen_render_diff(scr, &term->out_buf);
    if (st != MAG_OK) {
        return st;
    }
    if (term->out_buf.len == 0) {
        return MAG_OK;
    }
    return term_write_all(STDOUT_FILENO, term->out_buf.data, term->out_buf.len);
}

static void consume_in_buf(mag_term *term, size_t n) {
    if (n >= term->in_len) {
        term->in_len = 0;
        return;
    }
    memmove(term->in_buf, term->in_buf + n, term->in_len - n);
    term->in_len -= n;
}

bool mag_term_poll_key(mag_term *term, int timeout_ms, mag_key *out_key,
                       bool *out_resized) {
    if (out_resized != NULL) {
        *out_resized = false;
    }
    if (term == NULL || out_key == NULL) {
        return false;
    }

    if (mag_sigwinch_flag != 0) {
        mag_sigwinch_flag = 0;
        if (out_resized != NULL) {
            *out_resized = true;
        }
        return false;
    }

    size_t used = 0;
    if (term->in_len > 0 &&
        mag_term_decode_key(term->in_buf, term->in_len, false, out_key, &used)) {
        consume_in_buf(term, used);
        return out_key->kind != MAG_KEY_NONE;
    }

    /* If we have an incomplete ESC/UTF-8 prefix, wait briefly (25ms). */
    int wait_ms = term->in_len > 0 ? 25 : timeout_ms;
    struct pollfd pfd;
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    pfd.revents = 0;

    int rc = poll(&pfd, 1, wait_ms);
    if (mag_sigwinch_flag != 0) {
        mag_sigwinch_flag = 0;
        if (out_resized != NULL) {
            *out_resized = true;
        }
        return false;
    }

    if (rc > 0 && (pfd.revents & POLLIN)) {
        size_t space = sizeof(term->in_buf) - term->in_len;
        if (space > 0) {
            ssize_t n = read(STDIN_FILENO, term->in_buf + term->in_len, space);
            if (n > 0) {
                term->in_len += (size_t)n;
            }
        }
    }

    bool timed_out = (rc == 0);
    if (term->in_len > 0 &&
        mag_term_decode_key(term->in_buf, term->in_len, timed_out, out_key,
                            &used)) {
        consume_in_buf(term, used);
        return out_key->kind != MAG_KEY_NONE;
    }

    return false;
}
