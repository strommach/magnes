#include "keymap.h"

#include "editcore.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct mag_km_node {
    mag_key key;
    char *desc;
    char *group_desc;
    mag_binding_kind kind;
    int action_id;
    char *cmd;
    int lua_ref;
    struct mag_km_node **children;
    size_t child_count;
    size_t child_cap;
} mag_km_node;

struct mag_keymap {
    mag_km_node *roots[MAG_MODE_COUNT];
};

static char *km_strdup(const char *s) {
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

static bool km_ieq_n(const char *a, size_t a_len, const char *b) {
    size_t b_len = strlen(b);
    if (a_len != b_len) {
        return false;
    }
    for (size_t i = 0; i < a_len; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

mag_key mag_key_char(uint32_t cp, uint8_t mods) {
    mag_key k;
    k.kind = MAG_KEY_CHAR;
    k.cp = cp;
    k.mods = mods;
    return k;
}

mag_key mag_key_special(mag_key_kind kind, uint8_t mods) {
    mag_key k;
    k.kind = kind;
    k.cp = 0;
    k.mods = mods;
    return k;
}

bool mag_key_equal(mag_key a, mag_key b) {
    if (a.kind != b.kind || a.mods != b.mods) {
        return false;
    }
    if (a.kind == MAG_KEY_CHAR) {
        return a.cp == b.cp;
    }
    return true;
}

const char *mag_mode_name(mag_mode mode) {
    switch (mode) {
    case MAG_MODE_NORMAL:
        return "NORMAL";
    case MAG_MODE_INSERT:
        return "INSERT";
    case MAG_MODE_SELECT:
        return "SELECT";
    case MAG_MODE_COMMAND:
        return "COMMAND";
    case MAG_MODE_COUNT:
        break;
    }
    return "UNKNOWN";
}

static bool parse_bracket_token(const char *tok, size_t len, mag_key *out_key) {
    uint8_t mods = 0;
    const char *p = tok;
    const char *end = tok + len;

    while ((size_t)(end - p) >= 2 && p[1] == '-') {
        char m = (char)toupper((unsigned char)p[0]);
        if (m == 'C') {
            mods |= MAG_MOD_CTRL;
            p += 2;
        } else if (m == 'M' || m == 'A') {
            mods |= MAG_MOD_ALT;
            p += 2;
        } else if (m == 'S') {
            mods |= MAG_MOD_SHIFT;
            p += 2;
        } else {
            break;
        }
    }

    size_t rem = (size_t)(end - p);
    if (rem == 0) {
        return false;
    }

    if (km_ieq_n(p, rem, "Space")) {
        *out_key = mag_key_char(' ', mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Bar")) {
        *out_key = mag_key_char('|', mods);
        return true;
    }
    if (km_ieq_n(p, rem, "lt")) {
        *out_key = mag_key_char('<', mods);
        return true;
    }
    if (km_ieq_n(p, rem, "CR") || km_ieq_n(p, rem, "Enter") ||
        km_ieq_n(p, rem, "Return")) {
        *out_key = mag_key_special(MAG_KEY_ENTER, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Esc") || km_ieq_n(p, rem, "Escape")) {
        *out_key = mag_key_special(MAG_KEY_ESC, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Tab")) {
        *out_key = mag_key_special(MAG_KEY_TAB, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "BS") || km_ieq_n(p, rem, "Backspace")) {
        *out_key = mag_key_special(MAG_KEY_BACKSPACE, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Del") || km_ieq_n(p, rem, "Delete")) {
        *out_key = mag_key_special(MAG_KEY_DELETE, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Up")) {
        *out_key = mag_key_special(MAG_KEY_UP, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Down")) {
        *out_key = mag_key_special(MAG_KEY_DOWN, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Left")) {
        *out_key = mag_key_special(MAG_KEY_LEFT, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Right")) {
        *out_key = mag_key_special(MAG_KEY_RIGHT, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "Home")) {
        *out_key = mag_key_special(MAG_KEY_HOME, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "End")) {
        *out_key = mag_key_special(MAG_KEY_END, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "PageUp") || km_ieq_n(p, rem, "PgUp")) {
        *out_key = mag_key_special(MAG_KEY_PAGE_UP, mods);
        return true;
    }
    if (km_ieq_n(p, rem, "PageDown") || km_ieq_n(p, rem, "PgDn")) {
        *out_key = mag_key_special(MAG_KEY_PAGE_DOWN, mods);
        return true;
    }

    uint32_t cp = 0;
    size_t consumed = ec_utf8_decode(p, rem, &cp);
    if (consumed == rem && consumed > 0) {
        if ((mods & MAG_MOD_CTRL) != 0 && cp >= 'A' && cp <= 'Z') {
            cp = (uint32_t)(cp - 'A' + 'a');
        }
        *out_key = mag_key_char(cp, mods);
        return true;
    }

    return false;
}

mag_status mag_key_parse_seq(const char *seq, mag_key *out_keys, size_t cap,
                             size_t *out_len) {
    if (seq == NULL || seq[0] == '\0' || out_len == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    size_t total = strlen(seq);
    size_t i = 0;
    size_t count = 0;

    while (i < total) {
        mag_key k;
        if (seq[i] == '<') {
            const char *close = strchr(seq + i + 1, '>');
            if (close != NULL && close > seq + i + 1) {
                size_t tok_len = (size_t)(close - (seq + i + 1));
                if (!parse_bracket_token(seq + i + 1, tok_len, &k)) {
                    return MAG_ERR_INVALID_ARG;
                }
                i = (size_t)(close - seq) + 1;
            } else {
                k = mag_key_char('<', 0);
                i += 1;
            }
        } else {
            uint32_t cp = 0;
            size_t step = ec_utf8_decode(seq + i, total - i, &cp);
            if (step == 0) {
                return MAG_ERR_INVALID_ARG;
            }
            k = mag_key_char(cp, 0);
            i += step;
        }

        if (out_keys != NULL && count < cap) {
            out_keys[count] = k;
        }
        count++;
    }

    *out_len = count;
    if (out_keys != NULL && count > cap) {
        return MAG_ERR_INVALID_ARG;
    }
    return MAG_OK;
}

static const char *special_key_name(mag_key_kind kind) {
    switch (kind) {
    case MAG_KEY_ESC:
        return "Esc";
    case MAG_KEY_ENTER:
        return "CR";
    case MAG_KEY_TAB:
        return "Tab";
    case MAG_KEY_BACKSPACE:
        return "BS";
    case MAG_KEY_DELETE:
        return "Del";
    case MAG_KEY_UP:
        return "Up";
    case MAG_KEY_DOWN:
        return "Down";
    case MAG_KEY_LEFT:
        return "Left";
    case MAG_KEY_RIGHT:
        return "Right";
    case MAG_KEY_HOME:
        return "Home";
    case MAG_KEY_END:
        return "End";
    case MAG_KEY_PAGE_UP:
        return "PgUp";
    case MAG_KEY_PAGE_DOWN:
        return "PgDn";
    case MAG_KEY_NONE:
    case MAG_KEY_CHAR:
        break;
    }
    return "?";
}

size_t mag_key_format(mag_key key, char *out, size_t cap) {
    if (out == NULL || cap == 0) {
        return 0;
    }

    char base[16];
    bool needs_brackets = (key.mods != 0) || (key.kind != MAG_KEY_CHAR);

    if (key.kind == MAG_KEY_CHAR) {
        if (key.cp == ' ') {
            snprintf(base, sizeof(base), "Space");
            needs_brackets = true;
        } else {
            char utf8[5];
            size_t n = ec_utf8_encode(key.cp, utf8);
            if (n == 0) {
                utf8[0] = '?';
                n = 1;
            }
            utf8[n] = '\0';
            snprintf(base, sizeof(base), "%s", utf8);
        }
    } else {
        snprintf(base, sizeof(base), "%s", special_key_name(key.kind));
    }

    int written = 0;
    if (!needs_brackets) {
        written = snprintf(out, cap, "%s", base);
    } else {
        written = snprintf(out, cap, "<%s%s%s%s>",
                           (key.mods & MAG_MOD_CTRL) ? "C-" : "",
                           (key.mods & MAG_MOD_ALT) ? "M-" : "",
                           (key.mods & MAG_MOD_SHIFT) ? "S-" : "", base);
    }

    if (written < 0) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)written < cap ? (size_t)written : cap - 1;
}

static mag_km_node *km_node_create(mag_key key) {
    mag_km_node *n = (mag_km_node *)calloc(1, sizeof(*n));
    if (n == NULL) {
        return NULL;
    }
    n->key = key;
    return n;
}

static void km_node_destroy(mag_km_node *node) {
    if (node == NULL) {
        return;
    }
    for (size_t i = 0; i < node->child_count; i++) {
        km_node_destroy(node->children[i]);
    }
    free(node->children);
    free(node->desc);
    free(node->group_desc);
    free(node->cmd);
    free(node);
}

static mag_km_node *km_find_child(const mag_km_node *node, mag_key key,
                                  size_t *out_idx) {
    for (size_t i = 0; i < node->child_count; i++) {
        if (mag_key_equal(node->children[i]->key, key)) {
            if (out_idx != NULL) {
                *out_idx = i;
            }
            return node->children[i];
        }
    }
    return NULL;
}

static mag_km_node *km_get_or_add_child(mag_km_node *node, mag_key key) {
    mag_km_node *existing = km_find_child(node, key, NULL);
    if (existing != NULL) {
        return existing;
    }
    if (node->child_count == node->child_cap) {
        size_t new_cap = node->child_cap == 0 ? 4 : node->child_cap * 2;
        mag_km_node **next = (mag_km_node **)realloc(
            node->children, new_cap * sizeof(*next));
        if (next == NULL) {
            return NULL;
        }
        node->children = next;
        node->child_cap = new_cap;
    }
    mag_km_node *child = km_node_create(key);
    if (child == NULL) {
        return NULL;
    }
    node->children[node->child_count++] = child;
    return child;
}

mag_keymap *mag_keymap_create(void) {
    mag_keymap *km = (mag_keymap *)calloc(1, sizeof(*km));
    if (km == NULL) {
        return NULL;
    }
    for (int m = 0; m < MAG_MODE_COUNT; m++) {
        km->roots[m] = km_node_create(mag_key_special(MAG_KEY_NONE, 0));
        if (km->roots[m] == NULL) {
            mag_keymap_destroy(km);
            return NULL;
        }
    }
    return km;
}

void mag_keymap_destroy(mag_keymap *km) {
    if (km == NULL) {
        return;
    }
    for (int m = 0; m < MAG_MODE_COUNT; m++) {
        km_node_destroy(km->roots[m]);
    }
    free(km);
}

static bool km_valid_mode(mag_mode mode) {
    return (int)mode >= 0 && mode < MAG_MODE_COUNT;
}

static mag_status km_ensure_path(mag_keymap *km, mag_mode mode, const char *seq,
                                 mag_km_node **out_node) {
    if (km == NULL || !km_valid_mode(mode) || seq == NULL || seq[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }

    mag_key keys[32];
    size_t len = 0;
    mag_status st = mag_key_parse_seq(seq, keys, 32, &len);
    if (st != MAG_OK || len == 0) {
        return MAG_ERR_INVALID_ARG;
    }

    mag_km_node *cur = km->roots[mode];
    for (size_t i = 0; i < len; i++) {
        cur = km_get_or_add_child(cur, keys[i]);
        if (cur == NULL) {
            return MAG_ERR_NOMEM;
        }
    }
    *out_node = cur;
    return MAG_OK;
}

static mag_status km_set_desc(char **slot, const char *desc) {
    if (desc == NULL) {
        free(*slot);
        *slot = NULL;
        return MAG_OK;
    }
    char *copy = km_strdup(desc);
    if (copy == NULL) {
        return MAG_ERR_NOMEM;
    }
    free(*slot);
    *slot = copy;
    return MAG_OK;
}

mag_status mag_keymap_bind_action(mag_keymap *km, mag_mode mode,
                                  const char *seq, int action_id,
                                  const char *desc) {
    mag_km_node *node = NULL;
    mag_status st = km_ensure_path(km, mode, seq, &node);
    if (st != MAG_OK) {
        return st;
    }
    if (km_set_desc(&node->desc, desc) != MAG_OK) {
        return MAG_ERR_NOMEM;
    }
    free(node->cmd);
    node->cmd = NULL;
    node->kind = MAG_BIND_ACTION;
    node->action_id = action_id;
    node->lua_ref = 0;
    return MAG_OK;
}

mag_status mag_keymap_bind_command(mag_keymap *km, mag_mode mode,
                                   const char *seq, const char *cmd,
                                   const char *desc) {
    if (cmd == NULL || cmd[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    mag_km_node *node = NULL;
    mag_status st = km_ensure_path(km, mode, seq, &node);
    if (st != MAG_OK) {
        return st;
    }
    char *cmd_copy = km_strdup(cmd);
    if (cmd_copy == NULL) {
        return MAG_ERR_NOMEM;
    }
    if (km_set_desc(&node->desc, desc) != MAG_OK) {
        free(cmd_copy);
        return MAG_ERR_NOMEM;
    }
    free(node->cmd);
    node->cmd = cmd_copy;
    node->kind = MAG_BIND_COMMAND;
    node->action_id = 0;
    node->lua_ref = 0;
    return MAG_OK;
}

mag_status mag_keymap_bind_lua(mag_keymap *km, mag_mode mode, const char *seq,
                               int lua_ref, const char *desc) {
    mag_km_node *node = NULL;
    mag_status st = km_ensure_path(km, mode, seq, &node);
    if (st != MAG_OK) {
        return st;
    }
    if (km_set_desc(&node->desc, desc) != MAG_OK) {
        return MAG_ERR_NOMEM;
    }
    free(node->cmd);
    node->cmd = NULL;
    node->kind = MAG_BIND_LUA;
    node->action_id = 0;
    node->lua_ref = lua_ref;
    return MAG_OK;
}

mag_status mag_keymap_set_group_desc(mag_keymap *km, mag_mode mode,
                                     const char *prefix_seq, const char *desc) {
    mag_km_node *node = NULL;
    mag_status st = km_ensure_path(km, mode, prefix_seq, &node);
    if (st != MAG_OK) {
        return st;
    }
    return km_set_desc(&node->group_desc, desc);
}

static bool km_unbind_rec(mag_km_node *node, const mag_key *keys, size_t len,
                          bool *found) {
    if (len == 0) {
        if (node->kind != MAG_BIND_NONE) {
            *found = true;
            node->kind = MAG_BIND_NONE;
            node->action_id = 0;
            node->lua_ref = 0;
            free(node->cmd);
            node->cmd = NULL;
            free(node->desc);
            node->desc = NULL;
        }
        return node->child_count == 0 && node->kind == MAG_BIND_NONE &&
               node->group_desc == NULL;
    }

    size_t idx = 0;
    mag_km_node *child = km_find_child(node, keys[0], &idx);
    if (child == NULL) {
        return false;
    }

    if (km_unbind_rec(child, keys + 1, len - 1, found)) {
        km_node_destroy(child);
        for (size_t i = idx + 1; i < node->child_count; i++) {
            node->children[i - 1] = node->children[i];
        }
        node->child_count--;
    }

    return node->child_count == 0 && node->kind == MAG_BIND_NONE &&
           node->group_desc == NULL;
}

mag_status mag_keymap_unbind(mag_keymap *km, mag_mode mode, const char *seq) {
    if (km == NULL || !km_valid_mode(mode) || seq == NULL || seq[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    mag_key keys[32];
    size_t len = 0;
    mag_status st = mag_key_parse_seq(seq, keys, 32, &len);
    if (st != MAG_OK || len == 0) {
        return MAG_ERR_INVALID_ARG;
    }
    bool found = false;
    (void)km_unbind_rec(km->roots[mode], keys, len, &found);
    return found ? MAG_OK : MAG_ERR_NOT_FOUND;
}

static const mag_km_node *km_walk(const mag_keymap *km, mag_mode mode,
                                  const mag_key *keys, size_t len) {
    if (km == NULL || !km_valid_mode(mode)) {
        return NULL;
    }
    const mag_km_node *cur = km->roots[mode];
    for (size_t i = 0; i < len; i++) {
        cur = km_find_child(cur, keys[i], NULL);
        if (cur == NULL) {
            return NULL;
        }
    }
    return cur;
}

mag_km_match mag_keymap_lookup(const mag_keymap *km, mag_mode mode,
                               const mag_key *keys, size_t len,
                               mag_binding *out_binding,
                               const char **out_group_desc) {
    if (out_binding != NULL) {
        memset(out_binding, 0, sizeof(*out_binding));
    }
    if (out_group_desc != NULL) {
        *out_group_desc = NULL;
    }
    if (keys == NULL || len == 0) {
        return MAG_KM_NOMATCH;
    }

    const mag_km_node *node = km_walk(km, mode, keys, len);
    if (node == NULL) {
        return MAG_KM_NOMATCH;
    }

    if (out_group_desc != NULL) {
        *out_group_desc = node->group_desc != NULL ? node->group_desc
                                                   : node->desc;
    }

    bool has_binding = (node->kind != MAG_BIND_NONE);
    bool has_children = (node->child_count > 0);

    if (has_binding && out_binding != NULL) {
        out_binding->kind = node->kind;
        out_binding->action_id = node->action_id;
        out_binding->cmd = node->cmd;
        out_binding->lua_ref = node->lua_ref;
        out_binding->desc = node->desc;
    }

    if (has_binding && has_children) {
        return MAG_KM_AMBIGUOUS;
    }
    if (has_binding) {
        return MAG_KM_EXACT;
    }
    if (has_children) {
        return MAG_KM_PREFIX;
    }
    return MAG_KM_NOMATCH;
}

static int wk_cmp(const void *a, const void *b) {
    const mag_which_key_entry *ea = (const mag_which_key_entry *)a;
    const mag_which_key_entry *eb = (const mag_which_key_entry *)b;
    return strcmp(ea->label, eb->label);
}

size_t mag_keymap_which_key(const mag_keymap *km, mag_mode mode,
                            const mag_key *prefix_keys, size_t prefix_len,
                            mag_which_key_entry *out_entries, size_t cap) {
    const mag_km_node *node = km_walk(km, mode, prefix_keys, prefix_len);
    if (node == NULL || node->child_count == 0) {
        return 0;
    }

    size_t total = node->child_count;
    if (out_entries == NULL || cap == 0) {
        return total;
    }

    mag_which_key_entry *tmp =
        (mag_which_key_entry *)calloc(total, sizeof(*tmp));
    if (tmp == NULL) {
        return 0;
    }

    for (size_t i = 0; i < total; i++) {
        const mag_km_node *ch = node->children[i];
        tmp[i].key = ch->key;
        (void)mag_key_format(ch->key, tmp[i].label, sizeof(tmp[i].label));
        tmp[i].is_group = (ch->child_count > 0 && ch->kind == MAG_BIND_NONE);
        if (tmp[i].is_group && ch->group_desc != NULL) {
            tmp[i].desc = ch->group_desc;
        } else if (ch->desc != NULL) {
            tmp[i].desc = ch->desc;
        } else if (ch->group_desc != NULL) {
            tmp[i].desc = ch->group_desc;
        } else if (ch->kind == MAG_BIND_COMMAND && ch->cmd != NULL) {
            tmp[i].desc = ch->cmd;
        } else {
            tmp[i].desc = tmp[i].is_group ? "+prefix" : "";
        }
    }

    qsort(tmp, total, sizeof(*tmp), wk_cmp);
    size_t n = total < cap ? total : cap;
    memcpy(out_entries, tmp, n * sizeof(*out_entries));
    free(tmp);
    return total;
}
