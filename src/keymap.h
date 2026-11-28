#ifndef MAGNES_KEYMAP_H
#define MAGNES_KEYMAP_H

#include "magnes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum mag_mode {
    MAG_MODE_NORMAL = 0,
    MAG_MODE_INSERT = 1,
    MAG_MODE_SELECT = 2,
    MAG_MODE_COMMAND = 3,
    MAG_MODE_COUNT = 4
} mag_mode;

typedef enum mag_key_kind {
    MAG_KEY_NONE = 0,
    MAG_KEY_CHAR = 1,
    MAG_KEY_ESC = 2,
    MAG_KEY_ENTER = 3,
    MAG_KEY_TAB = 4,
    MAG_KEY_BACKSPACE = 5,
    MAG_KEY_DELETE = 6,
    MAG_KEY_UP = 7,
    MAG_KEY_DOWN = 8,
    MAG_KEY_LEFT = 9,
    MAG_KEY_RIGHT = 10,
    MAG_KEY_HOME = 11,
    MAG_KEY_END = 12,
    MAG_KEY_PAGE_UP = 13,
    MAG_KEY_PAGE_DOWN = 14
} mag_key_kind;

enum {
    MAG_MOD_CTRL = 1u << 0,
    MAG_MOD_ALT = 1u << 1,
    MAG_MOD_SHIFT = 1u << 2
};

typedef struct mag_key {
    mag_key_kind kind;
    uint32_t cp;
    uint8_t mods;
} mag_key;

typedef enum mag_binding_kind {
    MAG_BIND_NONE = 0,
    MAG_BIND_ACTION = 1,
    MAG_BIND_COMMAND = 2,
    MAG_BIND_LUA = 3
} mag_binding_kind;

typedef struct mag_binding {
    mag_binding_kind kind;
    int action_id;
    const char *cmd;
    int lua_ref;
    const char *desc;
} mag_binding;

typedef enum mag_km_match {
    MAG_KM_NOMATCH = 0,
    MAG_KM_PREFIX = 1,
    MAG_KM_EXACT = 2,
    MAG_KM_AMBIGUOUS = 3
} mag_km_match;

typedef struct mag_which_key_entry {
    mag_key key;
    char label[24];
    const char *desc;
    bool is_group;
} mag_which_key_entry;

typedef struct mag_keymap mag_keymap;

/* Key constructors & comparison. */
mag_key mag_key_char(uint32_t cp, uint8_t mods);
mag_key mag_key_special(mag_key_kind kind, uint8_t mods);
bool mag_key_equal(mag_key a, mag_key b);

/* Parses Vim/Kakoune key notation (e.g., "<Space>f", "gg", "<C-n>", "<M-|>"). */
mag_status mag_key_parse_seq(const char *seq, mag_key *out_keys, size_t cap,
                             size_t *out_len);

/* Formats a key for human-readable display (used in which-key popups). */
size_t mag_key_format(mag_key key, char *out, size_t cap);

/* Mode name helpers. */
const char *mag_mode_name(mag_mode mode);

/* Keymap trie lifecycle & mutation. */
mag_keymap *mag_keymap_create(void);
void mag_keymap_destroy(mag_keymap *km);

mag_status mag_keymap_bind_action(mag_keymap *km, mag_mode mode,
                                  const char *seq, int action_id,
                                  const char *desc);
mag_status mag_keymap_bind_command(mag_keymap *km, mag_mode mode,
                                   const char *seq, const char *cmd,
                                   const char *desc);
mag_status mag_keymap_bind_lua(mag_keymap *km, mag_mode mode, const char *seq,
                               int lua_ref, const char *desc);
mag_status mag_keymap_set_group_desc(mag_keymap *km, mag_mode mode,
                                     const char *prefix_seq, const char *desc);
mag_status mag_keymap_unbind(mag_keymap *km, mag_mode mode, const char *seq);

/* Prefix/exact lookup in the keymap trie. */
mag_km_match mag_keymap_lookup(const mag_keymap *km, mag_mode mode,
                               const mag_key *keys, size_t len,
                               mag_binding *out_binding,
                               const char **out_group_desc);

/* Introspects all valid next keys under prefix_keys for Kakoune which-key UI.
 * Writes up to cap sorted entries and returns the total number of entries. */
size_t mag_keymap_which_key(const mag_keymap *km, mag_mode mode,
                            const mag_key *prefix_keys, size_t prefix_len,
                            mag_which_key_entry *out_entries, size_t cap);

#endif /* MAGNES_KEYMAP_H */
