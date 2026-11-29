#ifndef MAGNES_SYNTAX_H
#define MAGNES_SYNTAX_H

#include "editor.h"
#include "magnes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum mag_syntax_backend {
    MAG_SYNTAX_NONE = 0,
    MAG_SYNTAX_BUILTIN = 1,
    MAG_SYNTAX_TREESITTER = 2
} mag_syntax_backend;

typedef struct mag_syntax mag_syntax;

mag_syntax *mag_syntax_create(void);
void mag_syntax_destroy(mag_syntax *syn);

/* Attaches syntax engine to ed (auto-highlights on BufOpen and BufChange). */
void mag_syntax_attach(mag_editor *ed, mag_syntax *syn);

/* Maps a file extension (e.g. ".odin" or "zig") to a language name. */
mag_status mag_syntax_register_ext(mag_syntax *syn, const char *ext,
                                   const char *lang);

/* Detects language name from file path (e.g. "foo.rs" -> "rust", or NULL). */
const char *mag_syntax_detect_lang(const mag_syntax *syn, const char *path);

/* Maps a Tree-sitter capture name (e.g. "keyword.control", "function.call")
 * to a semantic mag_hl_tag. */
mag_hl_tag mag_syntax_capture_to_hl(const char *capture_name);

/* Highlights buf into MAG_MARK_NS_SYNTAX using dlopen Tree-sitter if available
 * for the buffer's language, falling back to the built-in fast lexer. */
mag_syntax_backend mag_syntax_highlight_buffer(mag_syntax *syn,
                                               mag_buffer *buf);

/* Returns true if libtree-sitter shared library was dynamically loaded. */
bool mag_syntax_has_treesitter(const mag_syntax *syn);

/* Queries the active language and backend for a given buffer. */
const char *mag_syntax_buffer_lang(const mag_syntax *syn,
                                   const mag_buffer *buf);
mag_syntax_backend mag_syntax_buffer_backend(const mag_syntax *syn,
                                             const mag_buffer *buf);
const char *mag_syntax_backend_name(mag_syntax_backend backend);

#endif /* MAGNES_SYNTAX_H */
