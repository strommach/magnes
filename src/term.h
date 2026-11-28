#ifndef MAGNES_TERM_H
#define MAGNES_TERM_H

#include "keymap.h"
#include "magnes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct mag_rgb {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    bool is_set;
} mag_rgb;

enum {
    MAG_ATTR_BOLD = 1u << 0,
    MAG_ATTR_DIM = 1u << 1,
    MAG_ATTR_ITALIC = 1u << 2,
    MAG_ATTR_UNDERLINE = 1u << 3,
    MAG_ATTR_REVERSE = 1u << 4
};

typedef struct mag_style {
    mag_rgb fg;
    mag_rgb bg;
    uint8_t attrs;
} mag_style;

typedef enum mag_cursor_shape {
    MAG_CURSOR_BLOCK = 2,
    MAG_CURSOR_UNDERLINE = 4,
    MAG_CURSOR_BAR = 6
} mag_cursor_shape;

typedef struct mag_cell {
    uint32_t cp;
    mag_style style;
} mag_cell;

typedef struct mag_strbuf {
    char *data;
    size_t len;
    size_t cap;
} mag_strbuf;

typedef struct mag_screen {
    size_t width;
    size_t height;
    mag_cell *front;
    mag_cell *back;
    size_t cursor_row;
    size_t cursor_col;
    bool cursor_visible;
    mag_cursor_shape cursor_shape;
    mag_cursor_shape last_cursor_shape;
    bool force_full_redraw;
} mag_screen;

typedef struct mag_term mag_term;

/* Color & style constructors. */
mag_rgb mag_rgb_none(void);
mag_rgb mag_rgb_make(uint8_t r, uint8_t g, uint8_t b);
mag_style mag_style_default(void);
mag_style mag_style_make(mag_rgb fg, mag_rgb bg, uint8_t attrs);

/* Growable byte buffer for ANSI output assembly. */
void mag_strbuf_init(mag_strbuf *sb);
void mag_strbuf_free(mag_strbuf *sb);
void mag_strbuf_clear(mag_strbuf *sb);
mag_status mag_strbuf_append(mag_strbuf *sb, const char *data, size_t len);
mag_status mag_strbuf_append_str(mag_strbuf *sb, const char *s);
mag_status mag_strbuf_append_fmt(mag_strbuf *sb, const char *fmt, ...);

/* Double-buffered cell screen. */
mag_screen *mag_screen_create(size_t width, size_t height);
void mag_screen_destroy(mag_screen *scr);
mag_status mag_screen_resize(mag_screen *scr, size_t width, size_t height);
void mag_screen_clear(mag_screen *scr, mag_style style);
void mag_screen_clear_row(mag_screen *scr, size_t row, mag_style style);
void mag_screen_put_cell(mag_screen *scr, size_t row, size_t col, uint32_t cp,
                         mag_style style);
size_t mag_screen_put_str(mag_screen *scr, size_t row, size_t col,
                          size_t max_cols, const char *utf8, mag_style style);
void mag_screen_set_cursor(mag_screen *scr, size_t row, size_t col,
                           bool visible, mag_cursor_shape shape);
const mag_cell *mag_screen_get_back(const mag_screen *scr, size_t row,
                                    size_t col);

/* Computes minimal ANSI diff from front->back into out and swaps state. */
mag_status mag_screen_render_diff(mag_screen *scr, mag_strbuf *out);

/* Pure VT100/UTF-8/CSI/Alt input byte decoder (testable without a TTY).
 * Returns true if a key was decoded and sets *out_consumed.
 * Returns false if more bytes are needed (unless esc_timeout is true). */
bool mag_term_decode_key(const unsigned char *buf, size_t len, bool esc_timeout,
                         mag_key *out_key, size_t *out_consumed);

/* POSIX raw terminal lifecycle & I/O. */
mag_term *mag_term_create(void);
void mag_term_destroy(mag_term *term);
mag_status mag_term_enter(mag_term *term);
void mag_term_leave(mag_term *term);
mag_status mag_term_suspend(mag_term *term);
mag_status mag_term_resume(mag_term *term);
mag_status mag_term_get_size(const mag_term *term, size_t *out_width,
                             size_t *out_height);
mag_status mag_term_flush(mag_term *term, mag_screen *scr);

/* Polls stdin for next key event or terminal resize.
 * Returns true if a key was decoded into out_key. */
bool mag_term_poll_key(mag_term *term, int timeout_ms, mag_key *out_key,
                       bool *out_resized);

#endif /* MAGNES_TERM_H */
