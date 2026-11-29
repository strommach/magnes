#include "syntax.h"

#include <ctype.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAG_SYNTAX_MAX_FILE_BYTES (2u * 1024u * 1024u)
#define MAG_SYNTAX_MAX_MARKS 32768u

/* --------------------------------------------------------------------------
 * Minimal Tree-sitter C ABI (zero compile-time dependency, loaded via dlopen)
 * -------------------------------------------------------------------------- */

typedef struct TSParser TSParser;
typedef struct TSTree TSTree;
typedef struct TSLanguage TSLanguage;
typedef struct TSQuery TSQuery;
typedef struct TSQueryCursor TSQueryCursor;

typedef struct TSPoint {
    uint32_t row;
    uint32_t column;
} TSPoint;

typedef struct TSNode {
    uint32_t context[4];
    const void *id;
    const TSTree *tree;
} TSNode;

typedef struct TSInputEdit {
    uint32_t start_byte;
    uint32_t old_end_byte;
    uint32_t new_end_byte;
    TSPoint start_point;
    TSPoint old_end_point;
    TSPoint new_end_point;
} TSInputEdit;

typedef struct TSQueryCapture {
    TSNode node;
    uint32_t index;
} TSQueryCapture;

typedef struct TSQueryMatch {
    uint32_t id;
    uint16_t pattern_index;
    uint16_t capture_count;
    const TSQueryCapture *captures;
} TSQueryMatch;

typedef const TSLanguage *(*ts_lang_entry_fn)(void);

typedef struct mag_ts_api {
    void *lib_handle;
    bool probed;
    bool loaded;
    TSParser *(*parser_new)(void);
    void (*parser_delete)(TSParser *);
    bool (*parser_set_language)(TSParser *, const TSLanguage *);
    TSTree *(*parser_parse_string)(TSParser *, const TSTree *, const char *,
                                   uint32_t);
    void (*tree_delete)(TSTree *);
    void (*tree_edit)(TSTree *, const TSInputEdit *);
    TSNode (*tree_root_node)(const TSTree *);
    uint32_t (*node_start_byte)(TSNode);
    uint32_t (*node_end_byte)(TSNode);
    TSQuery *(*query_new)(const TSLanguage *, const char *, uint32_t,
                          uint32_t *, int *);
    void (*query_delete)(TSQuery *);
    const char *(*query_capture_name_for_id)(const TSQuery *, uint32_t,
                                             uint32_t *);
    TSQueryCursor *(*query_cursor_new)(void);
    void (*query_cursor_delete)(TSQueryCursor *);
    void (*query_cursor_exec)(TSQueryCursor *, const TSQuery *, TSNode);
    bool (*query_cursor_next_capture)(TSQueryCursor *, TSQueryMatch *,
                                      uint32_t *);
} mag_ts_api;

typedef struct mag_ts_grammar {
    char *lang;
    void *so_handle;
    const TSLanguage *language;
    TSQuery *hl_query;
    bool tried_load;
    bool available;
} mag_ts_grammar;

typedef struct mag_ts_buf_state {
    uint64_t buf_id;
    char *lang;
    mag_syntax_backend backend;
    TSTree *tree;
} mag_ts_buf_state;

typedef struct mag_ext_mapping {
    char *ext;
    char *lang;
} mag_ext_mapping;

struct mag_syntax {
    mag_ts_api ts;
    TSParser *parser;
    TSQueryCursor *cursor;

    mag_ts_grammar *grammars;
    size_t grammar_count;
    size_t grammar_cap;

    mag_ts_buf_state *buf_states;
    size_t buf_state_count;
    size_t buf_state_cap;

    mag_ext_mapping *custom_exts;
    size_t custom_ext_count;
    size_t custom_ext_cap;
};

static char *syn_strdup(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len + 1);
    return copy;
}

static bool syn_ieq(const char *a, const char *b) {
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

/* --------------------------------------------------------------------------
 * Language Detection (11+ Core Languages + Custom User Extensions)
 * -------------------------------------------------------------------------- */

typedef struct mag_builtin_ext {
    const char *ext;
    const char *lang;
} mag_builtin_ext;

static const mag_builtin_ext BUILTIN_EXTS[] = {
    {".c", "c"},
    {".h", "c"},
    {".cc", "cpp"},
    {".cpp", "cpp"},
    {".cxx", "cpp"},
    {".hh", "cpp"},
    {".hpp", "cpp"},
    {".hxx", "cpp"},
    {".java", "java"},
    {".py", "python"},
    {".pyi", "python"},
    {".js", "javascript"},
    {".mjs", "javascript"},
    {".cjs", "javascript"},
    {".jsx", "javascript"},
    {".ts", "typescript"},
    {".mts", "typescript"},
    {".cts", "typescript"},
    {".tsx", "typescript"},
    {".odin", "odin"},
    {".go", "go"},
    {".rs", "rust"},
    {".cs", "c_sharp"},
    {".rb", "ruby"},
    {".rake", "ruby"},
    {".lua", "lua"}};

const char *mag_syntax_detect_lang(const mag_syntax *syn, const char *path) {
    if (path == NULL || path[0] == '\0') {
        return NULL;
    }
    const char *base = strrchr(path, '/');
    base = base != NULL ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    if (dot == NULL || dot == base) {
        return NULL;
    }

    if (syn != NULL) {
        for (size_t i = syn->custom_ext_count; i > 0; i--) {
            if (syn_ieq(syn->custom_exts[i - 1].ext, dot)) {
                return syn->custom_exts[i - 1].lang;
            }
        }
    }

    size_t n = sizeof(BUILTIN_EXTS) / sizeof(BUILTIN_EXTS[0]);
    for (size_t i = 0; i < n; i++) {
        if (syn_ieq(BUILTIN_EXTS[i].ext, dot)) {
            return BUILTIN_EXTS[i].lang;
        }
    }
    return NULL;
}

mag_status mag_syntax_register_ext(mag_syntax *syn, const char *ext,
                                   const char *lang) {
    if (syn == NULL || ext == NULL || ext[0] == '\0' || lang == NULL ||
        lang[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }

    char normalized[64];
    if (ext[0] == '.') {
        snprintf(normalized, sizeof(normalized), "%s", ext);
    } else {
        snprintf(normalized, sizeof(normalized), ".%s", ext);
    }

    for (size_t i = 0; i < syn->custom_ext_count; i++) {
        if (syn_ieq(syn->custom_exts[i].ext, normalized)) {
            char *nl = syn_strdup(lang);
            if (nl == NULL) {
                return MAG_ERR_NOMEM;
            }
            free(syn->custom_exts[i].lang);
            syn->custom_exts[i].lang = nl;
            return MAG_OK;
        }
    }

    if (syn->custom_ext_count == syn->custom_ext_cap) {
        size_t next_cap =
            syn->custom_ext_cap == 0 ? 8 : syn->custom_ext_cap * 2;
        mag_ext_mapping *next = (mag_ext_mapping *)realloc(
            syn->custom_exts, next_cap * sizeof(*next));
        if (next == NULL) {
            return MAG_ERR_NOMEM;
        }
        syn->custom_exts = next;
        syn->custom_ext_cap = next_cap;
    }

    char *ec = syn_strdup(normalized);
    char *lc = syn_strdup(lang);
    if (ec == NULL || lc == NULL) {
        free(ec);
        free(lc);
        return MAG_ERR_NOMEM;
    }
    syn->custom_exts[syn->custom_ext_count].ext = ec;
    syn->custom_exts[syn->custom_ext_count].lang = lc;
    syn->custom_ext_count++;
    return MAG_OK;
}

mag_hl_tag mag_syntax_capture_to_hl(const char *capture_name) {
    if (capture_name == NULL || capture_name[0] == '\0') {
        return MAG_HL_NONE;
    }
    if (strncmp(capture_name, "comment", 7) == 0) {
        return MAG_HL_COMMENT;
    }
    if (strncmp(capture_name, "string", 6) == 0 ||
        strncmp(capture_name, "character", 9) == 0) {
        return MAG_HL_STRING;
    }
    if (strncmp(capture_name, "keyword", 7) == 0 ||
        strncmp(capture_name, "conditional", 11) == 0 ||
        strncmp(capture_name, "repeat", 6) == 0 ||
        strncmp(capture_name, "include", 7) == 0 ||
        strncmp(capture_name, "preproc", 7) == 0) {
        return MAG_HL_KEYWORD;
    }
    if (strncmp(capture_name, "number", 6) == 0 ||
        strncmp(capture_name, "float", 5) == 0 ||
        strncmp(capture_name, "boolean", 7) == 0 ||
        strncmp(capture_name, "constant", 8) == 0) {
        return MAG_HL_NUMBER;
    }
    if (strncmp(capture_name, "type", 4) == 0 ||
        strncmp(capture_name, "constructor", 11) == 0) {
        return MAG_HL_TYPE;
    }
    if (strncmp(capture_name, "function", 8) == 0 ||
        strncmp(capture_name, "method", 6) == 0) {
        return MAG_HL_FUNCTION;
    }
    if (strncmp(capture_name, "operator", 8) == 0) {
        return MAG_HL_OPERATOR;
    }
    return MAG_HL_NONE;
}

/* --------------------------------------------------------------------------
 * Tier 1: On-demand dlopen Tree-sitter Loader & Incremental Highlighter
 * -------------------------------------------------------------------------- */

static bool load_ts_sym(void *handle, const char *name, void **out) {
    *out = dlsym(handle, name);
    return *out != NULL;
}

static void ts_probe_runtime(mag_syntax *syn) {
    if (syn->ts.probed) {
        return;
    }
    syn->ts.probed = true;

    const char *candidates[] = {
        "libtree-sitter.dylib",
        "/opt/homebrew/lib/libtree-sitter.dylib",
        "/usr/local/lib/libtree-sitter.dylib",
        "libtree-sitter.so",
        "libtree-sitter.so.0",
        "/usr/lib/libtree-sitter.so",
        "/usr/local/lib/libtree-sitter.so"};

    void *h = NULL;
    size_t n = sizeof(candidates) / sizeof(candidates[0]);
    for (size_t i = 0; i < n; i++) {
        h = dlopen(candidates[i], RTLD_LAZY | RTLD_LOCAL);
        if (h != NULL) {
            break;
        }
    }
    if (h == NULL) {
        return;
    }

    void *sym = NULL;
    bool ok = true;
    ok = ok && load_ts_sym(h, "ts_parser_new", &sym);
    if (ok) {
        memcpy(&syn->ts.parser_new, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_parser_delete", &sym);
    if (ok) {
        memcpy(&syn->ts.parser_delete, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_parser_set_language", &sym);
    if (ok) {
        memcpy(&syn->ts.parser_set_language, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_parser_parse_string", &sym);
    if (ok) {
        memcpy(&syn->ts.parser_parse_string, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_tree_delete", &sym);
    if (ok) {
        memcpy(&syn->ts.tree_delete, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_tree_edit", &sym);
    if (ok) {
        memcpy(&syn->ts.tree_edit, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_tree_root_node", &sym);
    if (ok) {
        memcpy(&syn->ts.tree_root_node, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_node_start_byte", &sym);
    if (ok) {
        memcpy(&syn->ts.node_start_byte, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_node_end_byte", &sym);
    if (ok) {
        memcpy(&syn->ts.node_end_byte, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_new", &sym);
    if (ok) {
        memcpy(&syn->ts.query_new, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_delete", &sym);
    if (ok) {
        memcpy(&syn->ts.query_delete, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_capture_name_for_id", &sym);
    if (ok) {
        memcpy(&syn->ts.query_capture_name_for_id, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_cursor_new", &sym);
    if (ok) {
        memcpy(&syn->ts.query_cursor_new, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_cursor_delete", &sym);
    if (ok) {
        memcpy(&syn->ts.query_cursor_delete, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_cursor_exec", &sym);
    if (ok) {
        memcpy(&syn->ts.query_cursor_exec, &sym, sizeof(sym));
    }
    ok = ok && load_ts_sym(h, "ts_query_cursor_next_capture", &sym);
    if (ok) {
        memcpy(&syn->ts.query_cursor_next_capture, &sym, sizeof(sym));
    }

    if (!ok) {
        dlclose(h);
        return;
    }

    syn->ts.lib_handle = h;
    syn->ts.loaded = true;
    syn->parser = syn->ts.parser_new();
    syn->cursor = syn->ts.query_cursor_new();
}

static char *read_text_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (buf == NULL) {
        fclose(fp);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = '\0';
    *out_len = got;
    return buf;
}

static void build_config_base(char *out, size_t cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg != NULL && xdg[0] != '\0') {
        snprintf(out, cap, "%s/mag", xdg);
    } else if (home != NULL && home[0] != '\0') {
        snprintf(out, cap, "%s/.config/mag", home);
    } else {
        out[0] = '\0';
    }
}

static mag_ts_grammar *ts_get_grammar(mag_syntax *syn, const char *lang) {
    ts_probe_runtime(syn);
    if (!syn->ts.loaded || syn->parser == NULL || syn->cursor == NULL) {
        return NULL;
    }

    for (size_t i = 0; i < syn->grammar_count; i++) {
        if (strcmp(syn->grammars[i].lang, lang) == 0) {
            return syn->grammars[i].available ? &syn->grammars[i] : NULL;
        }
    }

    if (syn->grammar_count == syn->grammar_cap) {
        size_t next_cap = syn->grammar_cap == 0 ? 8 : syn->grammar_cap * 2;
        mag_ts_grammar *next = (mag_ts_grammar *)realloc(
            syn->grammars, next_cap * sizeof(*next));
        if (next == NULL) {
            return NULL;
        }
        syn->grammars = next;
        syn->grammar_cap = next_cap;
    }

    mag_ts_grammar *g = &syn->grammars[syn->grammar_count++];
    memset(g, 0, sizeof(*g));
    g->lang = syn_strdup(lang);
    g->tried_load = true;

    char cfg[512];
    build_config_base(cfg, sizeof(cfg));
    const char *home = getenv("HOME");

    char paths[6][768];
    size_t pcount = 0;
    if (cfg[0] != '\0') {
        snprintf(paths[pcount++], sizeof(paths[0]), "%s/parsers/%s.dylib", cfg,
                 lang);
        snprintf(paths[pcount++], sizeof(paths[0]), "%s/parsers/%s.so", cfg,
                 lang);
    }
    snprintf(paths[pcount++], sizeof(paths[0]), "runtime/parsers/%s.dylib",
             lang);
    snprintf(paths[pcount++], sizeof(paths[0]), "runtime/parsers/%s.so", lang);
    if (home != NULL && home[0] != '\0') {
        snprintf(paths[pcount++], sizeof(paths[0]),
                 "%s/.local/share/nvim/site/parser/%s.so", home, lang);
    }

    void *so = NULL;
    for (size_t i = 0; i < pcount; i++) {
        if (access(paths[i], R_OK) == 0) {
            so = dlopen(paths[i], RTLD_LAZY | RTLD_LOCAL);
            if (so != NULL) {
                break;
            }
        }
    }
    if (so == NULL) {
        return NULL;
    }

    char sym_name[128];
    snprintf(sym_name, sizeof(sym_name), "tree_sitter_%s", lang);
    void *sym = dlsym(so, sym_name);
    if (sym == NULL) {
        dlclose(so);
        return NULL;
    }
    ts_lang_entry_fn entry = NULL;
    memcpy(&entry, &sym, sizeof(sym));
    const TSLanguage *ts_lang = entry();
    if (ts_lang == NULL) {
        dlclose(so);
        return NULL;
    }

    /* Locate highlights.scm query file. */
    char qpaths[4][768];
    size_t qcount = 0;
    if (cfg[0] != '\0') {
        snprintf(qpaths[qcount++], sizeof(qpaths[0]),
                 "%s/queries/%s/highlights.scm", cfg, lang);
    }
    snprintf(qpaths[qcount++], sizeof(qpaths[0]),
             "runtime/queries/%s/highlights.scm", lang);

    char *qsrc = NULL;
    size_t qlen = 0;
    for (size_t i = 0; i < qcount; i++) {
        qsrc = read_text_file(qpaths[i], &qlen);
        if (qsrc != NULL) {
            break;
        }
    }
    if (qsrc == NULL) {
        dlclose(so);
        return NULL;
    }

    uint32_t err_off = 0;
    int err_type = 0;
    TSQuery *query =
        syn->ts.query_new(ts_lang, qsrc, (uint32_t)qlen, &err_off, &err_type);
    free(qsrc);
    if (query == NULL) {
        dlclose(so);
        return NULL;
    }

    g->so_handle = so;
    g->language = ts_lang;
    g->hl_query = query;
    g->available = true;
    return g;
}

static mag_ts_buf_state *get_or_add_buf_state(mag_syntax *syn, uint64_t id) {
    for (size_t i = 0; i < syn->buf_state_count; i++) {
        if (syn->buf_states[i].buf_id == id) {
            return &syn->buf_states[i];
        }
    }
    if (syn->buf_state_count == syn->buf_state_cap) {
        size_t next_cap = syn->buf_state_cap == 0 ? 8 : syn->buf_state_cap * 2;
        mag_ts_buf_state *next = (mag_ts_buf_state *)realloc(
            syn->buf_states, next_cap * sizeof(*next));
        if (next == NULL) {
            return NULL;
        }
        syn->buf_states = next;
        syn->buf_state_cap = next_cap;
    }
    mag_ts_buf_state *st = &syn->buf_states[syn->buf_state_count++];
    memset(st, 0, sizeof(*st));
    st->buf_id = id;
    return st;
}

static bool highlight_with_treesitter(mag_syntax *syn, mag_buffer *buf,
                                      const char *lang, const char *text,
                                      size_t len, mag_ts_buf_state *bst) {
    mag_ts_grammar *g = ts_get_grammar(syn, lang);
    if (g == NULL) {
        return false;
    }

    if (!syn->ts.parser_set_language(syn->parser, g->language)) {
        return false;
    }

    TSTree *new_tree =
        syn->ts.parser_parse_string(syn->parser, bst->tree, text, (uint32_t)len);
    if (new_tree == NULL) {
        return false;
    }
    if (bst->tree != NULL) {
        syn->ts.tree_delete(bst->tree);
    }
    bst->tree = new_tree;

    ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SYNTAX);
    TSNode root = syn->ts.tree_root_node(new_tree);
    syn->ts.query_cursor_exec(syn->cursor, g->hl_query, root);

    TSQueryMatch match;
    uint32_t cap_idx = 0;
    size_t marks_added = 0;

    while (marks_added < MAG_SYNTAX_MAX_MARKS &&
           syn->ts.query_cursor_next_capture(syn->cursor, &match, &cap_idx)) {
        if (cap_idx >= match.capture_count) {
            continue;
        }
        TSQueryCapture cap = match.captures[cap_idx];
        uint32_t name_len = 0;
        const char *cname = syn->ts.query_capture_name_for_id(
            g->hl_query, cap.index, &name_len);
        mag_hl_tag hl = mag_syntax_capture_to_hl(cname);
        if (hl == MAG_HL_NONE) {
            continue;
        }
        uint32_t s = syn->ts.node_start_byte(cap.node);
        uint32_t e = syn->ts.node_end_byte(cap.node);
        if (e <= s) {
            continue;
        }
        ec_extmark m;
        memset(&m, 0, sizeof(m));
        m.start = (size_t)s;
        m.end = (size_t)e;
        m.ns = MAG_MARK_NS_SYNTAX;
        m.tag = (uint32_t)hl;
        m.start_gravity = EC_GRAVITY_LEFT;
        m.end_gravity = EC_GRAVITY_RIGHT;
        (void)ec_marks_add(buf->marks, m, NULL);
        marks_added++;
    }

    return true;
}

/* --------------------------------------------------------------------------
 * Tier 2: Fast Built-in Table-Driven Lexer (11 Core Languages, Zero Deps)
 * -------------------------------------------------------------------------- */

typedef enum mag_comment_style {
    CMT_C_STYLE = 0, /* C-style line and block comments */
    CMT_HASH = 1,    /* Hash line comments (Python, Ruby) */
    CMT_LUA = 2      /* Lua double-dash and long-bracket comments */
} mag_comment_style;

typedef struct mag_lang_spec {
    const char *name;
    mag_comment_style comments;
    bool has_preproc;
    bool has_backtick_str;
    bool has_single_quote_str;
    const char *const *keywords;
    const char *const *types;
} mag_lang_spec;

static const char *const KW_C[] = {
    "auto",   "break",  "case",    "const",   "continue", "default", "do",
    "else",   "enum",   "extern",  "for",     "goto",     "if",      "inline",
    "return", "sizeof", "static",  "struct",  "switch",   "typedef", "union",
    "volatile", "while", "NULL",   "true",    "false",    NULL};
static const char *const TY_C[] = {
    "void",    "bool",     "char",     "short",   "int",     "long",
    "float",   "double",   "signed",   "unsigned","size_t",  "ssize_t",
    "int8_t",  "int16_t",  "int32_t",  "int64_t", "uint8_t", "uint16_t",
    "uint32_t","uint64_t", "uintptr_t","FILE",    NULL};

static const char *const KW_CPP[] = {
    "auto",      "break",    "case",      "catch",    "class",    "const",
    "constexpr", "continue", "default",   "delete",   "do",       "else",
    "enum",      "explicit", "extern",    "false",    "for",      "friend",
    "if",        "inline",   "namespace", "new",      "noexcept", "nullptr",
    "operator",  "override", "private",   "protected","public",   "return",
    "sizeof",    "static",   "struct",    "switch",   "template", "this",
    "throw",     "true",     "try",       "typedef",  "typename", "using",
    "virtual",   "while",    NULL};
static const char *const TY_CPP[] = {
    "void", "bool", "char", "int", "long", "float", "double", "size_t",
    "uint8_t", "uint32_t", "uint64_t", "int32_t", "int64_t", "string",
    "vector", "unique_ptr", "shared_ptr", NULL};

static const char *const KW_JAVA[] = {
    "abstract",  "assert",   "break",     "case",      "catch",    "class",
    "continue",  "default",  "do",        "else",      "enum",     "extends",
    "false",     "final",    "finally",   "for",       "if",       "implements",
    "import",    "instanceof","interface","new",       "null",     "package",
    "private",   "protected","public",    "record",    "return",   "static",
    "super",     "switch",   "synchronized","this",    "throw",    "throws",
    "true",      "try",      "var",       "while",     NULL};
static const char *const TY_JAVA[] = {
    "void", "boolean", "byte", "char", "short", "int", "long", "float",
    "double", "String", "Object", "List", "Map", "Set", "Integer", NULL};

static const char *const KW_PYTHON[] = {
    "False",  "None",    "True",   "and",    "as",     "assert", "async",
    "await",  "break",   "class",  "continue","def",   "del",    "elif",
    "else",   "except",  "finally","for",    "from",   "global", "if",
    "import", "in",      "is",     "lambda", "match",  "nonlocal","not",
    "or",     "pass",    "raise",  "return", "try",    "while",  "with",
    "yield",  NULL};
static const char *const TY_PYTHON[] = {
    "int", "float", "str", "bool", "bytes", "list", "dict", "set", "tuple",
    "object", "Any", "Optional", "List", "Dict", "Self", NULL};

static const char *const KW_JS[] = {
    "async",    "await",     "break",     "case",      "catch",     "class",
    "const",    "continue",  "debugger",  "default",   "delete",    "do",
    "else",     "export",    "extends",   "false",     "finally",   "for",
    "from",     "function",  "if",        "import",    "in",        "instanceof",
    "let",      "new",       "null",      "of",        "return",    "static",
    "super",    "switch",    "this",      "throw",     "true",      "try",
    "typeof",   "undefined", "var",       "void",      "while",     "yield",
    "interface","type",      "enum",      "implements","readonly",  "as",
    "private",  "public",    "protected", NULL};
static const char *const TY_JS[] = {
    "string", "number", "boolean", "any", "unknown", "never", "object",
    "symbol", "bigint", "Promise", "Array", "Record", "Map", "Set", NULL};

static const char *const KW_ODIN[] = {
    "auto_cast","bit_set",   "break",     "case",      "cast",      "context",
    "continue", "defer",     "distinct",  "do",        "dynamic",   "else",
    "enum",     "fallthrough","false",    "for",       "foreign",   "if",
    "import",   "in",        "map",       "matrix",    "nil",       "not_in",
    "or_break", "or_continue","or_else",  "or_return", "package",   "proc",
    "return",   "struct",    "switch",    "transmute", "true",      "typeid",
    "union",    "using",     "when",      "where",     NULL};
static const char *const TY_ODIN[] = {
    "bool",   "b8",     "b16",   "b32",    "b64",     "byte",   "rune",
    "string", "cstring","rawptr","any",    "int",     "uint",   "uintptr",
    "i8",     "i16",    "i32",   "i64",    "u8",      "u16",    "u32",
    "u64",    "f16",    "f32",   "f64",    NULL};

static const char *const KW_GO[] = {
    "break",  "case",      "chan",    "const",    "continue", "default",
    "defer",  "else",      "fallthrough","false", "for",      "func",
    "go",     "goto",      "if",      "import",   "interface","map",
    "nil",    "package",   "range",   "return",   "select",   "struct",
    "switch", "true",      "type",    "var",      NULL};
static const char *const TY_GO[] = {
    "any",   "bool",  "byte",   "error",  "float32", "float64", "int",
    "int8",  "int16", "int32",  "int64",  "rune",    "string",  "uint",
    "uint8", "uint16","uint32", "uint64", "uintptr", NULL};

static const char *const KW_RUST[] = {
    "as",     "async",  "await",  "break",  "const",  "continue", "crate",
    "dyn",    "else",   "enum",   "extern", "false",  "fn",       "for",
    "if",     "impl",   "in",     "let",    "loop",   "match",    "mod",
    "move",   "mut",    "pub",    "ref",    "return", "self",     "Self",
    "static", "struct", "super",  "trait",  "true",   "type",     "unsafe",
    "use",    "where",  "while",  NULL};
static const char *const TY_RUST[] = {
    "bool", "char", "str", "i8", "i16", "i32", "i64", "i128", "isize",
    "u8", "u16", "u32", "u64", "u128", "usize", "f32", "f64",
    "String", "Vec", "Option", "Result", "Box", NULL};

static const char *const KW_CSHARP[] = {
    "abstract",  "as",       "async",    "await",    "base",     "break",
    "case",      "catch",    "class",    "const",    "continue", "default",
    "delegate",  "do",       "else",     "enum",     "event",    "false",
    "finally",   "for",      "foreach",  "if",       "in",       "interface",
    "internal",  "is",       "lock",     "namespace","new",      "null",
    "out",       "override", "params",   "partial",  "private",  "protected",
    "public",    "readonly", "record",   "ref",      "return",   "sealed",
    "static",    "struct",   "switch",   "this",     "throw",    "true",
    "try",       "typeof",   "using",    "var",      "virtual",  "while",
    "yield",     NULL};
static const char *const TY_CSHARP[] = {
    "void", "bool", "byte", "char", "decimal", "double", "float", "int",
    "long", "object", "short", "string", "uint", "ulong", "Task", "List", NULL};

static const char *const KW_RUBY[] = {
    "BEGIN",  "END",    "alias",  "and",    "begin",  "break",  "case",
    "class",  "def",    "defined?","do",    "else",   "elsif",  "end",
    "ensure", "false",  "for",    "if",     "in",     "module", "next",
    "nil",    "not",    "or",     "redo",   "rescue", "retry",  "return",
    "self",   "super",  "then",   "true",   "undef",  "unless", "until",
    "when",   "while",  "yield",  "require","require_relative", NULL};
static const char *const TY_RUBY[] = {
    "String", "Integer", "Float", "Array", "Hash", "Symbol", "Object",
    "Module", "Class", "Proc", "Range", NULL};

static const char *const KW_LUA[] = {
    "and",    "break",  "do",     "else",   "elseif", "end",    "false",
    "for",    "function","goto",  "if",     "in",     "local",  "nil",
    "not",    "or",     "repeat", "return", "then",   "true",   "until",
    "while",  NULL};
static const char *const TY_LUA[] = {
    "string", "table", "math", "io", "os", "coroutine", "package", "mag", NULL};

static const mag_lang_spec BUILTIN_SPECS[] = {
    {"c", CMT_C_STYLE, true, false, true, KW_C, TY_C},
    {"cpp", CMT_C_STYLE, true, false, true, KW_CPP, TY_CPP},
    {"java", CMT_C_STYLE, false, false, true, KW_JAVA, TY_JAVA},
    {"python", CMT_HASH, false, false, true, KW_PYTHON, TY_PYTHON},
    {"javascript", CMT_C_STYLE, false, true, true, KW_JS, TY_JS},
    {"typescript", CMT_C_STYLE, false, true, true, KW_JS, TY_JS},
    {"odin", CMT_C_STYLE, false, true, true, KW_ODIN, TY_ODIN},
    {"go", CMT_C_STYLE, false, true, true, KW_GO, TY_GO},
    {"rust", CMT_C_STYLE, false, false, false, KW_RUST, TY_RUST},
    {"c_sharp", CMT_C_STYLE, true, false, true, KW_CSHARP, TY_CSHARP},
    {"ruby", CMT_HASH, false, true, true, KW_RUBY, TY_RUBY},
    {"lua", CMT_LUA, false, false, true, KW_LUA, TY_LUA}};

static const mag_lang_spec *find_builtin_spec(const char *lang) {
    size_t n = sizeof(BUILTIN_SPECS) / sizeof(BUILTIN_SPECS[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(BUILTIN_SPECS[i].name, lang) == 0) {
            return &BUILTIN_SPECS[i];
        }
    }
    return NULL;
}

static bool word_in_list(const char *s, size_t len, const char *const *list) {
    if (list == NULL) {
        return false;
    }
    for (size_t i = 0; list[i] != NULL; i++) {
        if (strlen(list[i]) == len && memcmp(s, list[i], len) == 0) {
            return true;
        }
    }
    return false;
}

static void add_syn_mark(ec_mark_set *marks, size_t start, size_t end,
                         mag_hl_tag tag, size_t *count) {
    if (end <= start || tag == MAG_HL_NONE || *count >= MAG_SYNTAX_MAX_MARKS) {
        return;
    }
    ec_extmark m;
    memset(&m, 0, sizeof(m));
    m.start = start;
    m.end = end;
    m.ns = MAG_MARK_NS_SYNTAX;
    m.tag = (uint32_t)tag;
    m.start_gravity = EC_GRAVITY_LEFT;
    m.end_gravity = EC_GRAVITY_RIGHT;
    (void)ec_marks_add(marks, m, NULL);
    (*count)++;
}

static bool is_ident_start(unsigned char c) {
    return isalpha(c) || c == '_';
}

static bool is_ident_cont(unsigned char c) {
    return isalnum(c) || c == '_';
}

static bool highlight_with_builtin(mag_buffer *buf, const char *lang,
                                   const char *text, size_t len) {
    const mag_lang_spec *spec = find_builtin_spec(lang);
    if (spec == NULL) {
        return false;
    }

    ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SYNTAX);

    size_t i = 0;
    size_t mcnt = 0;
    bool line_start = true;

    while (i < len && mcnt < MAG_SYNTAX_MAX_MARKS) {
        unsigned char c = (unsigned char)text[i];

        if (c == '\n') {
            line_start = true;
            i++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }

        /* Preprocessor directives (#include, #define, etc. at line start). */
        if (spec->has_preproc && line_start && c == '#') {
            size_t s = i++;
            while (i < len && (text[i] == ' ' || text[i] == '\t')) {
                i++;
            }
            while (i < len && is_ident_cont((unsigned char)text[i])) {
                i++;
            }
            add_syn_mark(buf->marks, s, i, MAG_HL_KEYWORD, &mcnt);
            line_start = false;
            continue;
        }
        line_start = false;

        /* Comments. */
        if (spec->comments == CMT_C_STYLE && c == '/' && i + 1 < len) {
            if (text[i + 1] == '/') {
                size_t s = i;
                while (i < len && text[i] != '\n') {
                    i++;
                }
                add_syn_mark(buf->marks, s, i, MAG_HL_COMMENT, &mcnt);
                continue;
            }
            if (text[i + 1] == '*') {
                size_t s = i;
                i += 2;
                while (i + 1 < len && !(text[i] == '*' && text[i + 1] == '/')) {
                    i++;
                }
                i = (i + 1 < len) ? i + 2 : len;
                add_syn_mark(buf->marks, s, i, MAG_HL_COMMENT, &mcnt);
                continue;
            }
        } else if (spec->comments == CMT_HASH && c == '#') {
            size_t s = i;
            while (i < len && text[i] != '\n') {
                i++;
            }
            add_syn_mark(buf->marks, s, i, MAG_HL_COMMENT, &mcnt);
            continue;
        } else if (spec->comments == CMT_LUA && c == '-' && i + 1 < len &&
                   text[i + 1] == '-') {
            size_t s = i;
            i += 2;
            if (i + 1 < len && text[i] == '[' && text[i + 1] == '[') {
                i += 2;
                while (i + 1 < len && !(text[i] == ']' && text[i + 1] == ']')) {
                    i++;
                }
                i = (i + 1 < len) ? i + 2 : len;
            } else {
                while (i < len && text[i] != '\n') {
                    i++;
                }
            }
            add_syn_mark(buf->marks, s, i, MAG_HL_COMMENT, &mcnt);
            continue;
        }

        /* String & char literals. */
        if (c == '"' || (spec->has_single_quote_str && c == '\'') ||
            (spec->has_backtick_str && c == '`')) {
            unsigned char q = c;
            size_t s = i++;
            while (i < len) {
                unsigned char ch = (unsigned char)text[i];
                if (ch == '\\' && q != '`' && i + 1 < len) {
                    i += 2;
                    continue;
                }
                if (ch == q) {
                    i++;
                    break;
                }
                if (ch == '\n' && q != '`') {
                    break;
                }
                i++;
            }
            add_syn_mark(buf->marks, s, i, MAG_HL_STRING, &mcnt);
            continue;
        }

        /* Numeric literals. */
        if (isdigit(c)) {
            size_t s = i++;
            while (i < len &&
                   (isalnum((unsigned char)text[i]) || text[i] == '_' ||
                    text[i] == '.')) {
                i++;
            }
            add_syn_mark(buf->marks, s, i, MAG_HL_NUMBER, &mcnt);
            continue;
        }

        /* Identifiers, keywords, built-in types, and function calls. */
        if (is_ident_start(c)) {
            size_t s = i++;
            while (i < len && is_ident_cont((unsigned char)text[i])) {
                i++;
            }
            size_t wlen = i - s;
            if (word_in_list(text + s, wlen, spec->keywords)) {
                add_syn_mark(buf->marks, s, i, MAG_HL_KEYWORD, &mcnt);
            } else if (word_in_list(text + s, wlen, spec->types)) {
                add_syn_mark(buf->marks, s, i, MAG_HL_TYPE, &mcnt);
            } else {
                size_t p = i;
                while (p < len && (text[p] == ' ' || text[p] == '\t')) {
                    p++;
                }
                if (p < len && text[p] == '(') {
                    add_syn_mark(buf->marks, s, i, MAG_HL_FUNCTION, &mcnt);
                }
            }
            continue;
        }

        i++;
    }

    return true;
}

/* --------------------------------------------------------------------------
 * Public Syntax API & Editor Event Wiring
 * -------------------------------------------------------------------------- */

mag_syntax *mag_syntax_create(void) {
    return (mag_syntax *)calloc(1, sizeof(mag_syntax));
}

void mag_syntax_destroy(mag_syntax *syn) {
    if (syn == NULL) {
        return;
    }
    for (size_t i = 0; i < syn->buf_state_count; i++) {
        if (syn->buf_states[i].tree != NULL && syn->ts.tree_delete != NULL) {
            syn->ts.tree_delete(syn->buf_states[i].tree);
        }
        free(syn->buf_states[i].lang);
    }
    free(syn->buf_states);

    for (size_t i = 0; i < syn->grammar_count; i++) {
        if (syn->grammars[i].hl_query != NULL &&
            syn->ts.query_delete != NULL) {
            syn->ts.query_delete(syn->grammars[i].hl_query);
        }
        if (syn->grammars[i].so_handle != NULL) {
            dlclose(syn->grammars[i].so_handle);
        }
        free(syn->grammars[i].lang);
    }
    free(syn->grammars);

    for (size_t i = 0; i < syn->custom_ext_count; i++) {
        free(syn->custom_exts[i].ext);
        free(syn->custom_exts[i].lang);
    }
    free(syn->custom_exts);

    if (syn->cursor != NULL && syn->ts.query_cursor_delete != NULL) {
        syn->ts.query_cursor_delete(syn->cursor);
    }
    if (syn->parser != NULL && syn->ts.parser_delete != NULL) {
        syn->ts.parser_delete(syn->parser);
    }
    if (syn->ts.lib_handle != NULL) {
        dlclose(syn->ts.lib_handle);
    }
    free(syn);
}

mag_syntax_backend mag_syntax_highlight_buffer(mag_syntax *syn,
                                               mag_buffer *buf) {
    if (syn == NULL || buf == NULL || buf->doc == NULL) {
        return MAG_SYNTAX_NONE;
    }

    const char *lang = mag_syntax_detect_lang(syn, buf->path);
    mag_ts_buf_state *bst = get_or_add_buf_state(syn, buf->id);
    if (lang == NULL || bst == NULL) {
        ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SYNTAX);
        if (bst != NULL) {
            bst->backend = MAG_SYNTAX_NONE;
        }
        return MAG_SYNTAX_NONE;
    }

    if (bst->lang == NULL || strcmp(bst->lang, lang) != 0) {
        free(bst->lang);
        bst->lang = syn_strdup(lang);
        if (bst->tree != NULL && syn->ts.tree_delete != NULL) {
            syn->ts.tree_delete(bst->tree);
            bst->tree = NULL;
        }
    }

    size_t len = ec_doc_byte_len(buf->doc);
    if (len == 0 || len > MAG_SYNTAX_MAX_FILE_BYTES) {
        ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SYNTAX);
        bst->backend = MAG_SYNTAX_NONE;
        return MAG_SYNTAX_NONE;
    }

    char *text = (char *)malloc(len + 1);
    if (text == NULL) {
        return MAG_SYNTAX_NONE;
    }
    size_t got = ec_doc_copy(buf->doc, 0, text, len);
    text[got] = '\0';

    mag_syntax_backend used = MAG_SYNTAX_NONE;
    if (highlight_with_treesitter(syn, buf, lang, text, got, bst)) {
        used = MAG_SYNTAX_TREESITTER;
    } else if (highlight_with_builtin(buf, lang, text, got)) {
        used = MAG_SYNTAX_BUILTIN;
    } else {
        ec_marks_clear_ns(buf->marks, MAG_MARK_NS_SYNTAX);
    }

    free(text);
    bst->backend = used;
    return used;
}

static void syntax_editor_event_cb(mag_editor *ed, mag_event_kind kind,
                                   uint64_t buf_id, const ec_edit_delta *delta,
                                   mag_mode prev_mode, void *ctx) {
    (void)prev_mode;
    mag_syntax *syn = (mag_syntax *)ctx;
    if (syn == NULL || ed == NULL) {
        return;
    }
    if (kind != MAG_EVT_BUF_OPEN && kind != MAG_EVT_BUF_CHANGE) {
        return;
    }
    mag_buffer *buf =
        buf_id != 0 ? mag_bufmgr_find_by_id(ed->bufmgr, buf_id)
                    : mag_editor_current_buf(ed);
    if (buf == NULL) {
        return;
    }

    /* Apply incremental TSInputEdit to existing Tree-sitter tree before reparse! */
    if (kind == MAG_EVT_BUF_CHANGE && delta != NULL && syn->ts.loaded &&
        syn->ts.tree_edit != NULL) {
        mag_ts_buf_state *bst = get_or_add_buf_state(syn, buf->id);
        if (bst != NULL && bst->tree != NULL) {
            TSInputEdit edit;
            edit.start_byte = (uint32_t)delta->start_byte;
            edit.old_end_byte = (uint32_t)delta->old_end_byte;
            edit.new_end_byte = (uint32_t)delta->new_end_byte;
            edit.start_point.row = (uint32_t)delta->start_pos.line;
            edit.start_point.column = (uint32_t)delta->start_pos.col;
            edit.old_end_point.row = (uint32_t)delta->old_end_pos.line;
            edit.old_end_point.column = (uint32_t)delta->old_end_pos.col;
            edit.new_end_point.row = (uint32_t)delta->new_end_pos.line;
            edit.new_end_point.column = (uint32_t)delta->new_end_pos.col;
            syn->ts.tree_edit(bst->tree, &edit);
        }
    }

    (void)mag_syntax_highlight_buffer(syn, buf);
}

void mag_syntax_attach(mag_editor *ed, mag_syntax *syn) {
    if (ed == NULL) {
        return;
    }
    ed->syntax_handler = syn != NULL ? syntax_editor_event_cb : NULL;
    ed->syntax_ctx = syn;
}

bool mag_syntax_has_treesitter(const mag_syntax *syn) {
    return syn != NULL && syn->ts.loaded;
}

const char *mag_syntax_buffer_lang(const mag_syntax *syn,
                                   const mag_buffer *buf) {
    if (syn == NULL || buf == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < syn->buf_state_count; i++) {
        if (syn->buf_states[i].buf_id == buf->id) {
            return syn->buf_states[i].lang;
        }
    }
    return mag_syntax_detect_lang(syn, buf->path);
}

mag_syntax_backend mag_syntax_buffer_backend(const mag_syntax *syn,
                                             const mag_buffer *buf) {
    if (syn == NULL || buf == NULL) {
        return MAG_SYNTAX_NONE;
    }
    for (size_t i = 0; i < syn->buf_state_count; i++) {
        if (syn->buf_states[i].buf_id == buf->id) {
            return syn->buf_states[i].backend;
        }
    }
    return MAG_SYNTAX_NONE;
}

const char *mag_syntax_backend_name(mag_syntax_backend backend) {
    switch (backend) {
    case MAG_SYNTAX_TREESITTER:
        return "tree-sitter";
    case MAG_SYNTAX_BUILTIN:
        return "builtin";
    case MAG_SYNTAX_NONE:
    default:
        return "none";
    }
}
