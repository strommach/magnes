#include "nav.h"

#include "iridium.h"
#include "rigel.h"
#include "rigel_fs.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAG_NAV_QUERY_MAX 512u
#define MAG_NAV_MAX_FILES 50000u
#define MAG_NAV_MAX_GREP_HITS 2000u
#define MAG_NAV_MAX_HITS_PER_FILE 50u
#define MAG_NAV_MAX_SNIPPET 220u
#define MAG_NAV_PREVIEW_LINES 48u
#define MAG_NAV_PREVIEW_READ_MAX 65536u
#define MAG_NAV_MAX_IGNORES 256u

typedef struct mag_grep_hit {
    size_t file_idx;
    size_t line_1based;
    size_t col_1based;
    char *loc;
    size_t loc_len;
    char *snippet;
    size_t snippet_len;
    size_t hl_start;
    size_t hl_end;
} mag_grep_hit;

typedef struct mag_strlist {
    char **items;
    size_t count;
    size_t cap;
} mag_strlist;

struct mag_nav_state {
    mag_picker_kind kind;
    char root_dir[1024];

    /* Editable UTF-8 query buffer. */
    char query[MAG_NAV_QUERY_MAX];
    size_t query_len;
    size_t query_cursor;

    /* Inline status/notice shown inside picker header/footer. */
    char notice[128];
    bool notice_is_error;

    /* Selection & scroll window state. */
    size_t selected;
    size_t scroll;
    size_t visible_rows;
    uint64_t generation;

    /* Iridium fuzzy-finder state (Files & Buffers). */
    ird_index index;
    ird_scratch scratch;
    ird_query parsed_query;
    ird_result *results;
    size_t results_cap;
    size_t result_count;

    /* Incremental subset narrowing state for Iridium. */
    char prev_query[MAG_NAV_QUERY_MAX];
    size_t prev_query_len;
    bool has_prev_query;
    uint32_t *narrow_buf;
    size_t narrow_cap;

    /* Rigel live-grep state. */
    mag_strlist grep_files; /* Display paths relative to root_dir */
    mag_grep_hit *grep_hits;
    size_t grep_hit_count;
    size_t grep_hit_cap;

    /* Cached preview for currently selected row. */
    mag_picker_preview preview;
    mag_picker_kind preview_kind;
    size_t preview_selected;
    uint64_t preview_gen;
    bool preview_valid;
};

/* --------------------------------------------------------------------------
 * Pure Parsing & Formatting Helpers
 * -------------------------------------------------------------------------- */

static size_t trim_trailing_newlines(const char *s, size_t len) {
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        len--;
    }
    return len;
}

bool mag_nav_parse_vimgrep(const char *line, char *out_path, size_t path_cap,
                           size_t *out_line, size_t *out_col) {
    if (line == NULL || out_path == NULL || path_cap == 0) {
        return false;
    }

    size_t len = trim_trailing_newlines(line, strlen(line));
    if (len == 0) {
        return false;
    }

    /* Find ":<digits>:<digits>:" or ":<digits>:" from left-to-right so matched
     * code containing colons does not confuse the parser. */
    for (size_t i = 0; i < len; i++) {
        if (line[i] != ':' || i == 0) {
            continue;
        }
        size_t p = i + 1;
        if (p >= len || !isdigit((unsigned char)line[p])) {
            continue;
        }
        size_t line_num = 0;
        while (p < len && isdigit((unsigned char)line[p])) {
            line_num = line_num * 10 + (size_t)(line[p] - '0');
            p++;
        }
        if (p >= len || line[p] != ':') {
            continue;
        }

        size_t col_num = 1;
        size_t q = p + 1;
        if (q < len && isdigit((unsigned char)line[q])) {
            size_t parsed_col = 0;
            while (q < len && isdigit((unsigned char)line[q])) {
                parsed_col = parsed_col * 10 + (size_t)(line[q] - '0');
                q++;
            }
            if (q < len && line[q] == ':') {
                col_num = parsed_col > 0 ? parsed_col : 1;
            }
        }

        if (i >= path_cap) {
            return false;
        }
        memcpy(out_path, line, i);
        out_path[i] = '\0';
        if (out_line != NULL) {
            *out_line = line_num > 0 ? line_num : 1;
        }
        if (out_col != NULL) {
            *out_col = col_num;
        }
        return true;
    }

    return false;
}

mag_status mag_nav_format_mru_buffers(const mag_bufmgr *mgr, mag_strbuf *out) {
    if (mgr == NULL || out == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    mag_strbuf_clear(out);

    size_t count = mag_bufmgr_count(mgr);
    if (count == 0) {
        return MAG_OK;
    }

    mag_buffer **mru = (mag_buffer **)calloc(count, sizeof(*mru));
    if (mru == NULL) {
        return MAG_ERR_NOMEM;
    }
    size_t got = mag_bufmgr_list_mru(mgr, mru, count);
    if (got > count) {
        got = count;
    }

    mag_status st = MAG_OK;
    for (size_t i = 0; i < got; i++) {
        const mag_buffer *b = mru[i];
        const char *dirty = mag_buffer_is_dirty(b) ? "[+]" : "   ";
        size_t lines = ec_doc_line_count(b->doc);
        st = mag_strbuf_append_fmt(out, "%llu\t%s %s (%zuL)\n",
                                   (unsigned long long)b->id, dirty,
                                   mag_buffer_display_name(b), lines);
        if (st != MAG_OK) {
            break;
        }
    }

    free(mru);
    return st;
}

bool mag_nav_parse_buffer_choice(const char *picker_output, uint64_t *out_id,
                                 bool *out_delete) {
    if (out_id != NULL) {
        *out_id = 0;
    }
    if (out_delete != NULL) {
        *out_delete = false;
    }
    if (picker_output == NULL || picker_output[0] == '\0') {
        return false;
    }

    const char *nl = strchr(picker_output, '\n');
    const char *entry = picker_output;
    bool del = false;

    if (nl != NULL) {
        size_t key_len = (size_t)(nl - picker_output);
        if (key_len == 6 && strncmp(picker_output, "ctrl-d", 6) == 0) {
            del = true;
        }
        entry = nl + 1;
    }

    if (*entry == '\0' || !isdigit((unsigned char)*entry)) {
        return false;
    }

    char *end = NULL;
    unsigned long long id = strtoull(entry, &end, 10);
    if (end == entry || id == 0) {
        return false;
    }

    if (out_id != NULL) {
        *out_id = (uint64_t)id;
    }
    if (out_delete != NULL) {
        *out_delete = del;
    }
    return true;
}

/* --------------------------------------------------------------------------
 * Open File & Jump to Location
 * -------------------------------------------------------------------------- */

mag_status mag_nav_open_location(mag_editor *ed, const char *path,
                                 size_t line_1based, size_t col_1based) {
    if (ed == NULL || path == NULL || path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }

    mag_buffer *buf = NULL;
    mag_status st = mag_bufmgr_open(ed->bufmgr, path, &buf);
    if (st != MAG_OK || buf == NULL) {
        mag_editor_set_status(ed, true, "cannot open \"%s\"", path);
        return st != MAG_OK ? st : MAG_ERR_IO;
    }

    if (line_1based > 0) {
        size_t total_lines = ec_doc_line_count(buf->doc);
        size_t target_line = line_1based - 1;
        if (target_line >= total_lines) {
            target_line = total_lines - 1;
        }
        ec_pos pos;
        pos.line = target_line;
        pos.col = col_1based > 0 ? col_1based - 1 : 0;

        size_t byte_off = 0;
        if (ec_doc_pos_to_byte(buf->doc, pos, &byte_off) == EC_OK) {
            byte_off = ec_doc_align_char(buf->doc, byte_off);
            (void)ec_sel_set_single(buf->sel, byte_off, byte_off);
            ec_pos actual;
            if (ec_doc_byte_to_pos(buf->doc, byte_off, &actual) == EC_OK) {
                ec_view_ensure_visible(buf->view, actual, 4, 4);
            }
        }
    }

    ed->mode = MAG_MODE_NORMAL;
    ed->select_linewise = false;
    mag_editor_set_status(ed, false, "\"%s\"", mag_buffer_display_name(buf));
    return MAG_OK;
}

/* --------------------------------------------------------------------------
 * Internal Memory & Path Helpers
 * -------------------------------------------------------------------------- */

static void strlist_free(mag_strlist *sl) {
    if (sl == NULL) {
        return;
    }
    for (size_t i = 0; i < sl->count; i++) {
        free(sl->items[i]);
    }
    free(sl->items);
    sl->items = NULL;
    sl->count = 0;
    sl->cap = 0;
}

static bool strlist_push(mag_strlist *sl, const char *s, size_t len) {
    if (sl->count == sl->cap) {
        size_t ncap = sl->cap > 0 ? sl->cap * 2 : 64;
        char **ni = (char **)realloc(sl->items, ncap * sizeof(*ni));
        if (ni == NULL) {
            return false;
        }
        sl->items = ni;
        sl->cap = ncap;
    }
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return false;
    }
    memcpy(copy, s, len);
    copy[len] = '\0';
    sl->items[sl->count++] = copy;
    return true;
}

static void grep_hits_clear(mag_nav_state *st) {
    for (size_t i = 0; i < st->grep_hit_count; i++) {
        free(st->grep_hits[i].loc);
        free(st->grep_hits[i].snippet);
    }
    st->grep_hit_count = 0;
}

static void preview_clear(mag_nav_state *st) {
    if (st->preview.lines != NULL) {
        for (size_t i = 0; i < st->preview.line_count; i++) {
            free(st->preview.lines[i]);
        }
        free(st->preview.lines);
        st->preview.lines = NULL;
    }
    st->preview.line_count = 0;
    st->preview.title[0] = '\0';
    st->preview.first_line_1based = 1;
    st->preview.focus_line_1based = 0;
    st->preview_valid = false;
}

static void state_reset_session(mag_nav_state *st) {
    st->kind = MAG_PICKER_NONE;
    st->query[0] = '\0';
    st->query_len = 0;
    st->query_cursor = 0;
    st->notice[0] = '\0';
    st->notice_is_error = false;
    st->selected = 0;
    st->scroll = 0;
    st->result_count = 0;
    st->prev_query[0] = '\0';
    st->prev_query_len = 0;
    st->has_prev_query = false;
    ird_index_clear(&st->index);
    grep_hits_clear(st);
    strlist_free(&st->grep_files);
    preview_clear(st);
    st->generation++;
}

static mag_nav_state *ensure_state(mag_nav_ctx *ctx) {
    if (ctx == NULL) {
        return NULL;
    }
    if (ctx->state != NULL) {
        return ctx->state;
    }
    mag_nav_state *st = (mag_nav_state *)calloc(1, sizeof(*st));
    if (st == NULL) {
        return NULL;
    }
    ird_index_init(&st->index);
    ird_scratch_init(&st->scratch);
    st->visible_rows = 12;
    ctx->state = st;
    return st;
}

void mag_nav_init(mag_nav_ctx *ctx) {
    if (ctx != NULL) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

void mag_nav_cleanup(mag_nav_ctx *ctx) {
    if (ctx == NULL || ctx->state == NULL) {
        return;
    }
    mag_nav_state *st = ctx->state;
    state_reset_session(st);
    ird_index_free(&st->index);
    ird_scratch_free(&st->scratch);
    free(st->results);
    free(st->narrow_buf);
    free(st->grep_hits);
    free(st);
    ctx->state = NULL;
}

static void set_notice(mag_nav_state *st, bool is_error, const char *msg) {
    if (msg == NULL) {
        st->notice[0] = '\0';
        st->notice_is_error = false;
        return;
    }
    snprintf(st->notice, sizeof(st->notice), "%s", msg);
    st->notice_is_error = is_error;
}

static const char *strip_root_prefix(const char *root, const char *path) {
    if (path == NULL) {
        return "";
    }
    if (root == NULL || strcmp(root, ".") == 0) {
        if (path[0] == '.' && path[1] == '/') {
            return path + 2;
        }
        return path;
    }
    size_t rlen = strlen(root);
    while (rlen > 0 && root[rlen - 1] == '/') {
        rlen--;
    }
    if (rlen > 0 && strncmp(path, root, rlen) == 0 && path[rlen] == '/') {
        return path + rlen + 1;
    }
    return path;
}

static bool join_root_path(const char *root, const char *rel, char *out,
                           size_t cap) {
    if (rel == NULL || out == NULL || cap == 0) {
        return false;
    }
    if (root == NULL || root[0] == '\0' || strcmp(root, ".") == 0 ||
        rel[0] == '/') {
        int n = snprintf(out, cap, "%s", rel);
        return n > 0 && (size_t)n < cap;
    }
    size_t rlen = strlen(root);
    while (rlen > 1 && root[rlen - 1] == '/') {
        rlen--;
    }
    int n = snprintf(out, cap, "%.*s/%s", (int)rlen, root, rel);
    return n > 0 && (size_t)n < cap;
}

/* --------------------------------------------------------------------------
 * Workspace Discovery (Rigel Walker + Lightweight .gitignore Exclusion)
 * -------------------------------------------------------------------------- */

static void load_gitignore_globs(const char *root, mag_strlist *out) {
    char gi_path[1024];
    if (!join_root_path(root, ".gitignore", gi_path, sizeof(gi_path))) {
        return;
    }
    FILE *fp = fopen(gi_path, "rb");
    if (fp == NULL) {
        return;
    }

    char line[512];
    while (out->count < MAG_NAV_MAX_IGNORES &&
           fgets(line, (int)sizeof(line), fp) != NULL) {
        size_t len = trim_trailing_newlines(line, strlen(line));
        size_t start = 0;
        while (start < len && (line[start] == ' ' || line[start] == '\t')) {
            start++;
        }
        while (len > start && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
            len--;
        }
        if (start >= len || line[start] == '#' || line[start] == '!') {
            continue;
        }
        if (line[start] == '/') {
            start++;
        }
        while (len > start && line[len - 1] == '/') {
            len--;
        }
        if (start >= len) {
            continue;
        }

        const char *pat = line + start;
        size_t plen = len - start;
        if (memchr(pat, '/', plen) != NULL) {
            char prefixed[520];
            int n = snprintf(prefixed, sizeof(prefixed), "*/%.*s", (int)plen,
                             pat);
            if (n > 0 && (size_t)n < sizeof(prefixed)) {
                (void)strlist_push(out, prefixed, (size_t)n);
            }
        } else {
            (void)strlist_push(out, pat, plen);
        }
    }
    (void)fclose(fp);
}

typedef struct walk_collect_ctx {
    const char *root;
    ird_index *index;
    mag_strlist *list;
    size_t max_files;
    size_t count;
} walk_collect_ctx;

static int walk_collect_cb(const char *path, void *userdata) {
    walk_collect_ctx *wc = (walk_collect_ctx *)userdata;
    if (wc->count >= wc->max_files) {
        return 1;
    }
    const char *rel = strip_root_prefix(wc->root, path);
    size_t rel_len = strlen(rel);
    if (rel_len == 0) {
        return 0;
    }
    if (wc->index != NULL) {
        if (!ird_index_add_copy(wc->index, rel, rel_len, NULL)) {
            return 1;
        }
    }
    if (wc->list != NULL) {
        if (!strlist_push(wc->list, rel, rel_len)) {
            return 1;
        }
    }
    wc->count++;
    return 0;
}

static void collect_workspace_files(const char *root, ird_index *out_index,
                                    mag_strlist *out_list) {
    mag_strlist excludes;
    memset(&excludes, 0, sizeof(excludes));
    (void)strlist_push(&excludes, ".git", 4);
    load_gitignore_globs(root, &excludes);

    rigel_walk_opts_t wopts = rigel_walk_opts_default();
    wopts.recursive = true;
    wopts.follow_symlinks = false;
    wopts.include_hidden = true;
    wopts.skip_vcs = true;
    wopts.exclude_globs = (const char *const *)excludes.items;
    wopts.exclude_glob_count = excludes.count;

    walk_collect_ctx wc;
    wc.root = root;
    wc.index = out_index;
    wc.list = out_list;
    wc.max_files = MAG_NAV_MAX_FILES;
    wc.count = 0;

    (void)rigel_walk(root, &wopts, walk_collect_cb, NULL, &wc);
    strlist_free(&excludes);
}

/* --------------------------------------------------------------------------
 * Selection & Scroll Helpers
 * -------------------------------------------------------------------------- */

static size_t current_match_count(const mag_nav_state *st) {
    if (st == NULL) {
        return 0;
    }
    if (st->kind == MAG_PICKER_GREP) {
        return st->grep_hit_count;
    }
    return st->result_count;
}

static void clamp_selection_and_scroll(mag_nav_state *st) {
    size_t count = current_match_count(st);
    if (count == 0) {
        st->selected = 0;
        st->scroll = 0;
        return;
    }
    if (st->selected >= count) {
        st->selected = count - 1;
    }
    size_t vis = st->visible_rows > 0 ? st->visible_rows : 1;
    if (st->selected < st->scroll) {
        st->scroll = st->selected;
    } else if (st->selected >= st->scroll + vis) {
        st->scroll = st->selected - vis + 1;
    }
    if (st->scroll + vis > count) {
        st->scroll = count > vis ? count - vis : 0;
    }
}

/* --------------------------------------------------------------------------
 * Iridium Fuzzy Filter Execution (Files & Buffers)
 * -------------------------------------------------------------------------- */

static bool ensure_results_cap(mag_nav_state *st, size_t need) {
    if (need <= st->results_cap) {
        return true;
    }
    size_t ncap = st->results_cap > 0 ? st->results_cap : 128;
    while (ncap < need) {
        ncap *= 2;
    }
    ird_result *nr = (ird_result *)realloc(st->results, ncap * sizeof(*nr));
    if (nr == NULL) {
        return false;
    }
    st->results = nr;
    st->results_cap = ncap;
    return true;
}

static bool ensure_narrow_cap(mag_nav_state *st, size_t need) {
    if (need <= st->narrow_cap) {
        return true;
    }
    size_t ncap = st->narrow_cap > 0 ? st->narrow_cap : 128;
    while (ncap < need) {
        ncap *= 2;
    }
    uint32_t *nb = (uint32_t *)realloc(st->narrow_buf, ncap * sizeof(*nb));
    if (nb == NULL) {
        return false;
    }
    st->narrow_buf = nb;
    st->narrow_cap = ncap;
    return true;
}

static void run_fuzzy_filter(mag_nav_state *st) {
    size_t total = st->index.count;
    if (total == 0) {
        st->result_count = 0;
        st->has_prev_query = false;
        clamp_selection_and_scroll(st);
        st->generation++;
        return;
    }
    if (!ensure_results_cap(st, total)) {
        st->result_count = 0;
        return;
    }

    const uint32_t flags = IRD_SMART_CASE | IRD_EXTENDED;
    ird_query_parse(&st->parsed_query, st->query, st->query_len, flags);

    if (st->query_len == 0 || st->parsed_query.count == 0) {
        for (size_t i = 0; i < total; i++) {
            st->results[i].index = (uint32_t)i;
            st->results[i].score = 0;
        }
        st->result_count = total;
        st->prev_query[0] = '\0';
        st->prev_query_len = 0;
        st->has_prev_query = false;
    } else if (st->has_prev_query &&
               ird_query_can_narrow(st->prev_query, st->prev_query_len,
                                    st->query, st->query_len, flags) &&
               ensure_narrow_cap(st, st->result_count)) {
        size_t prev_cnt = st->result_count;
        for (size_t i = 0; i < prev_cnt; i++) {
            st->narrow_buf[i] = st->results[i].index;
        }
        st->result_count = ird_search_subset(
            &st->index, st->narrow_buf, prev_cnt, &st->parsed_query,
            st->results, st->results_cap, &st->scratch);
        memcpy(st->prev_query, st->query, st->query_len + 1);
        st->prev_query_len = st->query_len;
        st->has_prev_query = true;
    } else {
        st->result_count =
            ird_search(&st->index, &st->parsed_query, st->results,
                       st->results_cap, &st->scratch);
        memcpy(st->prev_query, st->query, st->query_len + 1);
        st->prev_query_len = st->query_len;
        st->has_prev_query = true;
    }

    st->selected = 0;
    st->scroll = 0;
    clamp_selection_and_scroll(st);
    st->generation++;
}

/* --------------------------------------------------------------------------
 * Rigel Live-Grep Execution
 * -------------------------------------------------------------------------- */

typedef struct grep_run_ctx {
    mag_nav_state *st;
    size_t file_idx;
    const char *rel_path;
} grep_run_ctx;

static bool push_grep_hit(mag_nav_state *st, size_t file_idx,
                          const char *rel_path, const rigel_event_t *ev) {
    if (st->grep_hit_count >= MAG_NAV_MAX_GREP_HITS) {
        return false;
    }
    if (st->grep_hit_count == st->grep_hit_cap) {
        size_t ncap = st->grep_hit_cap > 0 ? st->grep_hit_cap * 2 : 128;
        if (ncap > MAG_NAV_MAX_GREP_HITS) {
            ncap = MAG_NAV_MAX_GREP_HITS;
        }
        mag_grep_hit *nh =
            (mag_grep_hit *)realloc(st->grep_hits, ncap * sizeof(*nh));
        if (nh == NULL) {
            return false;
        }
        st->grep_hits = nh;
        st->grep_hit_cap = ncap;
    }

    /* Trim leading indentation so code snippets stay compact and readable. */
    size_t lead = 0;
    while (lead < ev->line_len &&
           (ev->line[lead] == ' ' || ev->line[lead] == '\t')) {
        lead++;
    }
    if (lead > ev->match_start) {
        lead = ev->match_start;
    }

    size_t snip_start = lead;
    size_t snip_len = ev->line_len - snip_start;
    size_t hl_s = ev->match_start - snip_start;
    size_t hl_e = ev->match_end - snip_start;

    /* Window long lines around the match so it remains visible. */
    if (snip_len > MAG_NAV_MAX_SNIPPET) {
        if (hl_s > MAG_NAV_MAX_SNIPPET / 2) {
            size_t shift = hl_s - (MAG_NAV_MAX_SNIPPET / 3);
            if (shift + MAG_NAV_MAX_SNIPPET > snip_len) {
                shift = snip_len - MAG_NAV_MAX_SNIPPET;
            }
            snip_start += shift;
            hl_s = hl_s >= shift ? hl_s - shift : 0;
            hl_e = hl_e >= shift ? hl_e - shift : 0;
        }
        snip_len = MAG_NAV_MAX_SNIPPET;
        if (hl_s > snip_len) {
            hl_s = snip_len;
        }
        if (hl_e > snip_len) {
            hl_e = snip_len;
        }
    }

    size_t col_1based = ev->match_start + 1;
    char loc_buf[1088];
    int loc_n = snprintf(loc_buf, sizeof(loc_buf), "%s:%zu:%zu", rel_path,
                         ev->line_number, col_1based);
    if (loc_n <= 0) {
        return false;
    }
    size_t loc_len = (size_t)loc_n;
    if (loc_len >= sizeof(loc_buf)) {
        loc_len = sizeof(loc_buf) - 1;
    }

    char *loc_copy = (char *)malloc(loc_len + 1);
    char *snip_copy = (char *)malloc(snip_len + 1);
    if (loc_copy == NULL || snip_copy == NULL) {
        free(loc_copy);
        free(snip_copy);
        return false;
    }
    memcpy(loc_copy, loc_buf, loc_len);
    loc_copy[loc_len] = '\0';

    /* Normalize tabs/control chars in snippet for clean single-line display. */
    for (size_t i = 0; i < snip_len; i++) {
        unsigned char ch = (unsigned char)ev->line[snip_start + i];
        snip_copy[i] = (ch == '\t' || ch == '\r') ? ' ' : (char)ch;
    }
    snip_copy[snip_len] = '\0';

    mag_grep_hit *h = &st->grep_hits[st->grep_hit_count++];
    h->file_idx = file_idx;
    h->line_1based = ev->line_number > 0 ? ev->line_number : 1;
    h->col_1based = col_1based;
    h->loc = loc_copy;
    h->loc_len = loc_len;
    h->snippet = snip_copy;
    h->snippet_len = snip_len;
    h->hl_start = hl_s;
    h->hl_end = hl_e;
    return true;
}

static int grep_match_cb(const rigel_event_t *ev, void *userdata) {
    if (ev == NULL || ev->kind != RIGEL_EVENT_MATCH) {
        return 0;
    }
    grep_run_ctx *g = (grep_run_ctx *)userdata;
    if (!push_grep_hit(g->st, g->file_idx, g->rel_path, ev)) {
        return 1;
    }
    if (g->st->grep_hit_count >= MAG_NAV_MAX_GREP_HITS) {
        return 1;
    }
    return 0;
}

static void run_live_grep(mag_nav_state *st) {
    grep_hits_clear(st);
    set_notice(st, false, NULL);

    if (st->query_len == 0) {
        st->selected = 0;
        st->scroll = 0;
        st->generation++;
        return;
    }

    rigel_status_t rerr = RIGEL_OK;
    rigel_matcher_t *matcher =
        rigel_compile(st->query, st->query_len, RIGEL_FLAG_SMART_CASE, &rerr);
    if (matcher == NULL && rerr == RIGEL_ERR_SYNTAX) {
        matcher = rigel_compile(st->query, st->query_len,
                                RIGEL_FLAG_SMART_CASE | RIGEL_FLAG_FIXED,
                                &rerr);
        if (matcher != NULL) {
            set_notice(st, false, "[literal]");
        }
    }
    if (matcher == NULL) {
        set_notice(st, true, "invalid pattern");
        st->selected = 0;
        st->scroll = 0;
        st->generation++;
        return;
    }

    rigel_opts_t ropts = rigel_opts_default();
    ropts.max_matches = MAG_NAV_MAX_HITS_PER_FILE;

    for (size_t i = 0; i < st->grep_files.count; i++) {
        if (st->grep_hit_count >= MAG_NAV_MAX_GREP_HITS) {
            break;
        }
        const char *rel = st->grep_files.items[i];
        char full[1024];
        if (!join_root_path(st->root_dir, rel, full, sizeof(full))) {
            continue;
        }
        grep_run_ctx gctx;
        gctx.st = st;
        gctx.file_idx = i;
        gctx.rel_path = rel;
        (void)rigel_search_file(matcher, full, &ropts, RIGEL_BINARY_SKIP, NULL,
                                grep_match_cb, &gctx, NULL);
    }

    rigel_matcher_free(matcher);
    st->selected = 0;
    st->scroll = 0;
    clamp_selection_and_scroll(st);
    st->generation++;
}

/* --------------------------------------------------------------------------
 * Buffer Index Loader (MRU)
 * -------------------------------------------------------------------------- */

static void reload_buffer_index(mag_editor *ed, mag_nav_state *st) {
    ird_index_clear(&st->index);
    st->has_prev_query = false;

    size_t count = mag_bufmgr_count(ed->bufmgr);
    if (count == 0) {
        run_fuzzy_filter(st);
        return;
    }

    mag_buffer **mru = (mag_buffer **)calloc(count, sizeof(*mru));
    if (mru == NULL) {
        run_fuzzy_filter(st);
        return;
    }
    size_t got = mag_bufmgr_list_mru(ed->bufmgr, mru, count);
    if (got > count) {
        got = count;
    }

    for (size_t i = 0; i < got; i++) {
        const mag_buffer *b = mru[i];
        const char *dirty = mag_buffer_is_dirty(b) ? "[+]" : "   ";
        size_t lines = ec_doc_line_count(b->doc);
        char label[512];
        int n = snprintf(label, sizeof(label), "%s %s (%zuL)", dirty,
                         mag_buffer_display_name(b), lines);
        if (n > 0) {
            size_t len = (size_t)n;
            if (len >= sizeof(label)) {
                len = sizeof(label) - 1;
            }
            (void)ird_index_add_copy(&st->index, label, len,
                                     (void *)(uintptr_t)b->id);
        }
    }
    free(mru);
    run_fuzzy_filter(st);
}

/* --------------------------------------------------------------------------
 * UTF-8 Query Editing
 * -------------------------------------------------------------------------- */

static size_t encode_utf8(uint32_t cp, char out[4]) {
    if (cp <= 0x7Fu) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FFu) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return 0;
}

static size_t utf8_prev_boundary(const char *s, size_t pos) {
    if (pos == 0) {
        return 0;
    }
    pos--;
    while (pos > 0 && (((unsigned char)s[pos] & 0xC0u) == 0x80u)) {
        pos--;
    }
    return pos;
}

static size_t utf8_next_boundary(const char *s, size_t len, size_t pos) {
    if (pos >= len) {
        return len;
    }
    pos++;
    while (pos < len && (((unsigned char)s[pos] & 0xC0u) == 0x80u)) {
        pos++;
    }
    return pos;
}

static bool query_insert_cp(mag_nav_state *st, uint32_t cp) {
    char bytes[4];
    size_t blen = encode_utf8(cp, bytes);
    if (blen == 0 || st->query_len + blen >= MAG_NAV_QUERY_MAX) {
        return false;
    }
    size_t tail = st->query_len - st->query_cursor;
    if (tail > 0) {
        memmove(st->query + st->query_cursor + blen,
                st->query + st->query_cursor, tail);
    }
    memcpy(st->query + st->query_cursor, bytes, blen);
    st->query_len += blen;
    st->query_cursor += blen;
    st->query[st->query_len] = '\0';
    return true;
}

static bool query_backspace(mag_nav_state *st) {
    if (st->query_cursor == 0) {
        return false;
    }
    size_t prev = utf8_prev_boundary(st->query, st->query_cursor);
    size_t del = st->query_cursor - prev;
    size_t tail = st->query_len - st->query_cursor;
    if (tail > 0) {
        memmove(st->query + prev, st->query + st->query_cursor, tail);
    }
    st->query_len -= del;
    st->query_cursor = prev;
    st->query[st->query_len] = '\0';
    return true;
}

static bool query_delete_fwd(mag_nav_state *st) {
    if (st->query_cursor >= st->query_len) {
        return false;
    }
    size_t next = utf8_next_boundary(st->query, st->query_len, st->query_cursor);
    size_t del = next - st->query_cursor;
    size_t tail = st->query_len - next;
    if (tail > 0) {
        memmove(st->query + st->query_cursor, st->query + next, tail);
    }
    st->query_len -= del;
    st->query[st->query_len] = '\0';
    return true;
}

static bool query_delete_word(mag_nav_state *st) {
    if (st->query_cursor == 0) {
        return false;
    }
    size_t p = st->query_cursor;
    while (p > 0 && st->query[p - 1] == ' ') {
        p--;
    }
    while (p > 0 && st->query[p - 1] != ' ') {
        p--;
    }
    size_t del = st->query_cursor - p;
    size_t tail = st->query_len - st->query_cursor;
    if (tail > 0) {
        memmove(st->query + p, st->query + st->query_cursor, tail);
    }
    st->query_len -= del;
    st->query_cursor = p;
    st->query[st->query_len] = '\0';
    return true;
}

static void refresh_query_results(mag_nav_state *st) {
    if (st->kind == MAG_PICKER_GREP) {
        run_live_grep(st);
    } else if (st->kind == MAG_PICKER_FILES || st->kind == MAG_PICKER_BUFFERS) {
        set_notice(st, false, NULL);
        run_fuzzy_filter(st);
    }
}

/* --------------------------------------------------------------------------
 * Picker Actions (Confirm / Close / Delete Buffer / Key Handling)
 * -------------------------------------------------------------------------- */

static mag_nav_state *state_from_editor(const mag_editor *ed) {
    if (ed == NULL || !ed->picker_active || ed->picker_ctx == NULL) {
        return NULL;
    }
    mag_nav_ctx *nc = (mag_nav_ctx *)ed->picker_ctx;
    if (nc->state == NULL || nc->state->kind == MAG_PICKER_NONE) {
        return NULL;
    }
    return nc->state;
}

void mag_nav_close(mag_editor *ed) {
    if (ed == NULL) {
        return;
    }
    if (ed->picker_ctx != NULL) {
        mag_nav_ctx *nc = (mag_nav_ctx *)ed->picker_ctx;
        if (nc->state != NULL) {
            state_reset_session(nc->state);
        }
    }
    ed->picker_active = false;
}

static mag_status confirm_selection(mag_editor *ed, mag_nav_state *st) {
    size_t count = current_match_count(st);
    if (count == 0 || st->selected >= count) {
        mag_nav_close(ed);
        return MAG_OK;
    }

    if (st->kind == MAG_PICKER_FILES) {
        uint32_t item_idx = st->results[st->selected].index;
        size_t plen = 0;
        const char *rel = ird_index_text(&st->index, item_idx, &plen);
        char full[1024];
        bool ok = rel != NULL &&
                  join_root_path(st->root_dir, rel, full, sizeof(full));
        mag_nav_close(ed);
        if (!ok) {
            return MAG_ERR_INVALID_ARG;
        }
        return mag_nav_open_location(ed, full, 0, 0);
    }

    if (st->kind == MAG_PICKER_GREP) {
        const mag_grep_hit *hit = &st->grep_hits[st->selected];
        const char *rel = hit->file_idx < st->grep_files.count
                              ? st->grep_files.items[hit->file_idx]
                              : NULL;
        size_t line = hit->line_1based;
        size_t col = hit->col_1based;
        char full[1024];
        bool ok = rel != NULL &&
                  join_root_path(st->root_dir, rel, full, sizeof(full));
        mag_nav_close(ed);
        if (!ok) {
            return MAG_ERR_INVALID_ARG;
        }
        return mag_nav_open_location(ed, full, line, col);
    }

    if (st->kind == MAG_PICKER_BUFFERS) {
        uint32_t item_idx = st->results[st->selected].index;
        uint64_t buf_id = (uint64_t)(uintptr_t)st->index.items[item_idx].userdata;
        mag_nav_close(ed);
        mag_status sw = mag_bufmgr_switch(ed->bufmgr, buf_id);
        if (sw == MAG_OK) {
            mag_editor_set_status(
                ed, false, "%s",
                mag_buffer_display_name(mag_editor_current_buf(ed)));
        }
        return sw;
    }

    mag_nav_close(ed);
    return MAG_OK;
}

static mag_status delete_selected_buffer(mag_editor *ed, mag_nav_state *st) {
    if (st->kind != MAG_PICKER_BUFFERS || st->result_count == 0 ||
        st->selected >= st->result_count) {
        return MAG_OK;
    }
    uint32_t item_idx = st->results[st->selected].index;
    uint64_t buf_id = (uint64_t)(uintptr_t)st->index.items[item_idx].userdata;
    size_t prev_sel = st->selected;

    mag_status cl = mag_bufmgr_close(ed->bufmgr, buf_id, false);
    if (cl == MAG_ERR_DIRTY) {
        set_notice(st, true, "buffer modified (save or use :bd!)");
        mag_editor_set_status(ed, true, "buffer modified (save or use :bd!)");
        return cl;
    }
    if (mag_bufmgr_count(ed->bufmgr) == 0) {
        (void)mag_bufmgr_new_empty(ed->bufmgr, NULL, false);
    }
    mag_editor_set_status(ed, false, "closed buffer %llu",
                          (unsigned long long)buf_id);
    set_notice(st, false, "closed buffer");
    reload_buffer_index(ed, st);
    st->selected = prev_sel;
    clamp_selection_and_scroll(st);
    return cl;
}

static void move_selection(mag_nav_state *st, int delta) {
    size_t count = current_match_count(st);
    if (count == 0) {
        return;
    }
    if (delta > 0) {
        size_t step = (size_t)delta;
        if (st->selected + step >= count) {
            st->selected = count - 1;
        } else {
            st->selected += step;
        }
    } else if (delta < 0) {
        size_t step = (size_t)(-delta);
        if (step > st->selected) {
            st->selected = 0;
        } else {
            st->selected -= step;
        }
    }
    clamp_selection_and_scroll(st);
}

static mag_status picker_handle_key(mag_editor *ed, mag_key key, void *ctx) {
    mag_nav_ctx *nc = (mag_nav_ctx *)ctx;
    if (ed == NULL || nc == NULL || nc->state == NULL ||
        nc->state->kind == MAG_PICKER_NONE) {
        if (ed != NULL) {
            ed->picker_active = false;
        }
        return MAG_OK;
    }
    mag_nav_state *st = nc->state;

    bool ctrl = (key.mods & MAG_MOD_CTRL) != 0;
    bool alt = (key.mods & MAG_MOD_ALT) != 0;

    if (key.kind == MAG_KEY_ESC ||
        (ctrl && key.kind == MAG_KEY_CHAR && (key.cp == 'c' || key.cp == 'g'))) {
        mag_nav_close(ed);
        mag_editor_set_status(ed, false, "");
        return MAG_OK;
    }

    if (key.kind == MAG_KEY_ENTER) {
        return confirm_selection(ed, st);
    }

    /* Navigation inside results list. */
    if (key.kind == MAG_KEY_DOWN || key.kind == MAG_KEY_TAB ||
        (ctrl && key.kind == MAG_KEY_CHAR && (key.cp == 'n' || key.cp == 'j'))) {
        move_selection(st, 1);
        return MAG_OK;
    }
    if (key.kind == MAG_KEY_UP ||
        (ctrl && key.kind == MAG_KEY_CHAR && (key.cp == 'p' || key.cp == 'k'))) {
        move_selection(st, -1);
        return MAG_OK;
    }
    if (key.kind == MAG_KEY_PAGE_DOWN ||
        (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'f')) {
        int step = (int)(st->visible_rows > 2 ? st->visible_rows / 2 : 1);
        move_selection(st, step);
        return MAG_OK;
    }
    if (key.kind == MAG_KEY_PAGE_UP ||
        (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'b')) {
        int step = (int)(st->visible_rows > 2 ? st->visible_rows / 2 : 1);
        move_selection(st, -step);
        return MAG_OK;
    }

    if (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'd') {
        if (st->kind == MAG_PICKER_BUFFERS) {
            return delete_selected_buffer(ed, st);
        }
        int step = (int)(st->visible_rows > 2 ? st->visible_rows / 2 : 1);
        move_selection(st, step);
        return MAG_OK;
    }

    /* Query cursor movement. */
    if (key.kind == MAG_KEY_LEFT) {
        st->query_cursor = utf8_prev_boundary(st->query, st->query_cursor);
        return MAG_OK;
    }
    if (key.kind == MAG_KEY_RIGHT) {
        st->query_cursor =
            utf8_next_boundary(st->query, st->query_len, st->query_cursor);
        return MAG_OK;
    }
    if (key.kind == MAG_KEY_HOME ||
        (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'a')) {
        st->query_cursor = 0;
        return MAG_OK;
    }
    if (key.kind == MAG_KEY_END ||
        (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'e')) {
        st->query_cursor = st->query_len;
        return MAG_OK;
    }

    /* Query editing. */
    bool changed = false;
    if (key.kind == MAG_KEY_BACKSPACE ||
        (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'h')) {
        changed = query_backspace(st);
    } else if (key.kind == MAG_KEY_DELETE) {
        changed = query_delete_fwd(st);
    } else if (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'u') {
        if (st->query_len > 0) {
            st->query[0] = '\0';
            st->query_len = 0;
            st->query_cursor = 0;
            changed = true;
        }
    } else if (ctrl && key.kind == MAG_KEY_CHAR && key.cp == 'w') {
        changed = query_delete_word(st);
    } else if (!ctrl && !alt && key.kind == MAG_KEY_CHAR && key.cp >= 0x20u) {
        changed = query_insert_cp(st, key.cp);
    }

    if (changed) {
        refresh_query_results(st);
    }
    return MAG_OK;
}

/* --------------------------------------------------------------------------
 * Preview Loader (Cached per Selection)
 * -------------------------------------------------------------------------- */

static bool preview_push_line(mag_picker_preview *pv, const char *data,
                              size_t len, size_t *cap) {
    if (pv->line_count == *cap) {
        size_t ncap = *cap > 0 ? *cap * 2 : 32;
        char **nl = (char **)realloc(pv->lines, ncap * sizeof(*nl));
        if (nl == NULL) {
            return false;
        }
        pv->lines = nl;
        *cap = ncap;
    }
    while (len > 0 && (data[len - 1] == '\r' || data[len - 1] == '\n')) {
        len--;
    }
    if (len > 256) {
        len = 256;
    }
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        copy[i] = data[i] == '\t' ? ' ' : data[i];
    }
    copy[len] = '\0';
    pv->lines[pv->line_count++] = copy;
    return true;
}

static void load_file_preview(mag_nav_state *st, const char *display_path,
                              const char *full_path, size_t focus_line_1based) {
    preview_clear(st);
    snprintf(st->preview.title, sizeof(st->preview.title), "%s",
             display_path != NULL ? display_path : "");
    st->preview.focus_line_1based = focus_line_1based;

    FILE *fp = fopen(full_path, "rb");
    if (fp == NULL) {
        size_t cap = 0;
        (void)preview_push_line(&st->preview, "[cannot open file]", 18, &cap);
        st->preview.first_line_1based = 1;
        st->preview_valid = true;
        return;
    }

    /* Quick binary sniff on the start of file. */
    char probe[4096];
    size_t probe_n = fread(probe, 1, sizeof(probe), fp);
    if (rigel_is_binary(probe, probe_n)) {
        (void)fclose(fp);
        size_t cap = 0;
        (void)preview_push_line(&st->preview, "[binary file]", 13, &cap);
        st->preview.first_line_1based = 1;
        st->preview.focus_line_1based = 0;
        st->preview_valid = true;
        return;
    }

    rewind(fp);
    size_t start_line = focus_line_1based > 10 ? focus_line_1based - 10 : 1;
    size_t end_line = start_line + MAG_NAV_PREVIEW_LINES - 1;
    st->preview.first_line_1based = start_line;

    size_t cap = 0;
    size_t cur_line = 1;
    size_t bytes_read = 0;
    char buf[1024];

    while (cur_line <= end_line && bytes_read < MAG_NAV_PREVIEW_READ_MAX * 8u &&
           fgets(buf, (int)sizeof(buf), fp) != NULL) {
        size_t blen = strlen(buf);
        bytes_read += blen;
        bool has_nl = (blen > 0 && buf[blen - 1] == '\n');

        if (cur_line >= start_line &&
            st->preview.line_count < MAG_NAV_PREVIEW_LINES) {
            (void)preview_push_line(&st->preview, buf, blen, &cap);
        }

        /* Skip remainder of overlong lines cleanly. */
        if (!has_nl) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
                bytes_read++;
                if (bytes_read >= MAG_NAV_PREVIEW_READ_MAX * 8u) {
                    break;
                }
            }
        }
        cur_line++;
    }

    (void)fclose(fp);
    st->preview_valid = true;
}

static void load_buffer_preview(const mag_editor *ed, mag_nav_state *st,
                                uint64_t buf_id) {
    preview_clear(st);
    mag_buffer *buf = mag_bufmgr_find_by_id(ed->bufmgr, buf_id);
    if (buf == NULL) {
        st->preview_valid = true;
        return;
    }
    snprintf(st->preview.title, sizeof(st->preview.title), "%s",
             mag_buffer_display_name(buf));

    size_t total_lines = ec_doc_line_count(buf->doc);
    ec_cursor pcur = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
    ec_pos pos;
    pos.line = 0;
    pos.col = 0;
    (void)ec_doc_byte_to_pos(buf->doc, pcur.head, &pos);

    size_t focus_1 = pos.line + 1;
    size_t start_0 = pos.line > 8 ? pos.line - 8 : 0;
    st->preview.first_line_1based = start_0 + 1;
    st->preview.focus_line_1based = focus_1;

    size_t cap = 0;
    char lbuf[512];
    for (size_t ln = start_0;
         ln < total_lines && st->preview.line_count < MAG_NAV_PREVIEW_LINES;
         ln++) {
        ec_range rng;
        if (ec_doc_line_range(buf->doc, ln, false, &rng) == EC_OK) {
            size_t len = rng.end > rng.start ? rng.end - rng.start : 0;
            if (len > sizeof(lbuf)) {
                len = sizeof(lbuf);
            }
            size_t got = ec_doc_copy(buf->doc, rng.start, lbuf, len);
            (void)preview_push_line(&st->preview, lbuf, got, &cap);
        } else {
            (void)preview_push_line(&st->preview, "", 0, &cap);
        }
    }
    st->preview_valid = true;
}

/* --------------------------------------------------------------------------
 * Public Navigation Commands (<Space>f, <Space>/, <Space>b)
 * -------------------------------------------------------------------------- */

static void open_picker_common(mag_editor *ed, mag_nav_ctx *ctx,
                               mag_nav_state *st, mag_picker_kind kind) {
    state_reset_session(st);
    st->kind = kind;
    const char *root =
        (ctx->root_dir != NULL && ctx->root_dir[0] != '\0') ? ctx->root_dir : ".";
    snprintf(st->root_dir, sizeof(st->root_dir), "%s", root);
    mag_editor_close_popup(ed);
    ed->picker_active = true;
    ed->picker_key_handler = picker_handle_key;
    ed->picker_ctx = ctx;
}

mag_status mag_nav_find_files(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL || ctx == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    mag_nav_state *st = ensure_state(ctx);
    if (st == NULL) {
        return MAG_ERR_NOMEM;
    }

    open_picker_common(ed, ctx, st, MAG_PICKER_FILES);
    collect_workspace_files(st->root_dir, &st->index, NULL);
    run_fuzzy_filter(st);
    return MAG_OK;
}

mag_status mag_nav_live_grep(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL || ctx == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    mag_nav_state *st = ensure_state(ctx);
    if (st == NULL) {
        return MAG_ERR_NOMEM;
    }

    open_picker_common(ed, ctx, st, MAG_PICKER_GREP);
    collect_workspace_files(st->root_dir, NULL, &st->grep_files);
    return MAG_OK;
}

mag_status mag_nav_switch_buffer(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL || ctx == NULL) {
        return MAG_ERR_INVALID_ARG;
    }
    mag_nav_state *st = ensure_state(ctx);
    if (st == NULL) {
        return MAG_ERR_NOMEM;
    }

    open_picker_common(ed, ctx, st, MAG_PICKER_BUFFERS);
    reload_buffer_index(ed, st);
    return MAG_OK;
}

/* --------------------------------------------------------------------------
 * Read-Only Picker Inspection API (for Renderer & Tests)
 * -------------------------------------------------------------------------- */

bool mag_nav_is_open(const mag_editor *ed) {
    return state_from_editor(ed) != NULL;
}

mag_picker_kind mag_nav_picker_kind(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    return st != NULL ? st->kind : MAG_PICKER_NONE;
}

const char *mag_nav_picker_title(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL) {
        return "";
    }
    switch (st->kind) {
    case MAG_PICKER_FILES:
        return "Files (iridium + rigel)";
    case MAG_PICKER_GREP:
        return "Live Grep (rigel)";
    case MAG_PICKER_BUFFERS:
        return "Buffers (iridium)";
    case MAG_PICKER_NONE:
    default:
        return "";
    }
}

const char *mag_nav_picker_prompt(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL) {
        return "";
    }
    switch (st->kind) {
    case MAG_PICKER_FILES:
        return "files> ";
    case MAG_PICKER_GREP:
        return "grep> ";
    case MAG_PICKER_BUFFERS:
        return "buffers> ";
    case MAG_PICKER_NONE:
    default:
        return "";
    }
}

const char *mag_nav_picker_hint(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL) {
        return "";
    }
    if (st->kind == MAG_PICKER_BUFFERS) {
        return "Enter: switch | Ctrl-D: close | Ctrl-N/P: move | Esc: cancel";
    }
    return "Enter: open | Ctrl-N/P: move | Esc: cancel";
}

const char *mag_nav_picker_query(const mag_editor *ed, size_t *out_len,
                                 size_t *out_cursor) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL) {
        if (out_len != NULL) {
            *out_len = 0;
        }
        if (out_cursor != NULL) {
            *out_cursor = 0;
        }
        return "";
    }
    if (out_len != NULL) {
        *out_len = st->query_len;
    }
    if (out_cursor != NULL) {
        *out_cursor = st->query_cursor;
    }
    return st->query;
}

const char *mag_nav_picker_notice(const mag_editor *ed, bool *out_is_error) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL || st->notice[0] == '\0') {
        if (out_is_error != NULL) {
            *out_is_error = false;
        }
        return NULL;
    }
    if (out_is_error != NULL) {
        *out_is_error = st->notice_is_error;
    }
    return st->notice;
}

size_t mag_nav_picker_total_count(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL) {
        return 0;
    }
    if (st->kind == MAG_PICKER_GREP) {
        return st->grep_files.count;
    }
    return st->index.count;
}

size_t mag_nav_picker_match_count(const mag_editor *ed) {
    return current_match_count(state_from_editor(ed));
}

size_t mag_nav_picker_selected(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    return st != NULL ? st->selected : 0;
}

size_t mag_nav_picker_scroll(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    return st != NULL ? st->scroll : 0;
}

void mag_nav_picker_set_visible_rows(const mag_editor *ed, size_t visible_rows) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL || visible_rows == 0) {
        return;
    }
    st->visible_rows = visible_rows;
    clamp_selection_and_scroll(st);
}

bool mag_nav_picker_get_row(const mag_editor *ed, size_t match_idx,
                            mag_picker_row *out_row) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL || out_row == NULL) {
        return false;
    }
    memset(out_row, 0, sizeof(*out_row));

    if (st->kind == MAG_PICKER_GREP) {
        if (match_idx >= st->grep_hit_count) {
            return false;
        }
        const mag_grep_hit *h = &st->grep_hits[match_idx];
        out_row->prefix = h->loc;
        out_row->prefix_len = h->loc_len;
        out_row->text = h->snippet;
        out_row->text_len = h->snippet_len;
        out_row->hl_span_start = h->hl_start;
        out_row->hl_span_end = h->hl_end;
        return true;
    }

    if (match_idx >= st->result_count) {
        return false;
    }
    uint32_t item_idx = st->results[match_idx].index;
    size_t tlen = 0;
    const char *text = ird_index_text(&st->index, item_idx, &tlen);
    if (text == NULL) {
        return false;
    }

    out_row->text = text;
    out_row->text_len = tlen;
    if (st->kind == MAG_PICKER_BUFFERS && tlen >= 3 &&
        memcmp(text, "[+]", 3) == 0) {
        out_row->is_dirty = true;
    }
    if (st->query_len > 0 && st->parsed_query.count > 0) {
        (void)ird_query_match_positions(&st->parsed_query, text, tlen,
                                        out_row->hl_pos, MAG_PICKER_HL_MAX,
                                        &out_row->hl_count, &st->scratch);
    }
    return true;
}

const mag_picker_preview *mag_nav_picker_get_preview(const mag_editor *ed) {
    mag_nav_state *st = state_from_editor(ed);
    if (st == NULL) {
        return NULL;
    }
    size_t count = current_match_count(st);
    if (count == 0 || st->selected >= count) {
        return NULL;
    }
    if (st->preview_valid && st->preview_kind == st->kind &&
        st->preview_selected == st->selected &&
        st->preview_gen == st->generation) {
        return &st->preview;
    }

    if (st->kind == MAG_PICKER_FILES) {
        uint32_t item_idx = st->results[st->selected].index;
        const char *rel = ird_index_text(&st->index, item_idx, NULL);
        char full[1024];
        if (rel != NULL &&
            join_root_path(st->root_dir, rel, full, sizeof(full))) {
            load_file_preview(st, rel, full, 0);
        }
    } else if (st->kind == MAG_PICKER_GREP) {
        const mag_grep_hit *h = &st->grep_hits[st->selected];
        const char *rel = h->file_idx < st->grep_files.count
                              ? st->grep_files.items[h->file_idx]
                              : NULL;
        char full[1024];
        if (rel != NULL &&
            join_root_path(st->root_dir, rel, full, sizeof(full))) {
            load_file_preview(st, rel, full, h->line_1based);
        }
    } else if (st->kind == MAG_PICKER_BUFFERS) {
        uint32_t item_idx = st->results[st->selected].index;
        uint64_t buf_id = (uint64_t)(uintptr_t)st->index.items[item_idx].userdata;
        load_buffer_preview(ed, st, buf_id);
    }

    st->preview_kind = st->kind;
    st->preview_selected = st->selected;
    st->preview_gen = st->generation;
    return st->preview_valid ? &st->preview : NULL;
}

/* --------------------------------------------------------------------------
 * Editor Attachment
 * -------------------------------------------------------------------------- */

static mag_status editor_nav_dispatch(mag_editor *ed, mag_action nav_action,
                                      void *ctx) {
    mag_nav_ctx *nc = (mag_nav_ctx *)ctx;
    if (nav_action == MAG_ACT_NAV_FILES) {
        return mag_nav_find_files(ed, nc);
    }
    if (nav_action == MAG_ACT_NAV_GREP) {
        return mag_nav_live_grep(ed, nc);
    }
    if (nav_action == MAG_ACT_NAV_BUFFERS) {
        return mag_nav_switch_buffer(ed, nc);
    }
    return MAG_ERR_INVALID_ARG;
}

static void editor_picker_cleanup(void *ctx) {
    mag_nav_cleanup((mag_nav_ctx *)ctx);
}

void mag_nav_attach(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL) {
        return;
    }
    ed->nav_handler = editor_nav_dispatch;
    ed->nav_ctx = ctx;
    ed->picker_key_handler = picker_handle_key;
    ed->picker_cleanup = editor_picker_cleanup;
    ed->picker_ctx = ctx;
}
