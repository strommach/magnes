#ifndef MAGNES_BUFFER_H
#define MAGNES_BUFFER_H

#include "editcore.h"
#include "magnes.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAG_MARK_NS_SEARCH 1u
#define MAG_MARK_NS_VISUAL 2u
#define MAG_MARK_NS_USER   3u
#define MAG_MARK_NS_SYNTAX 4u
#define MAG_MARK_NS_DIAG   5u

/* Semantic highlight tags stored in ec_extmark.tag for syntax/diag/plugins. */
typedef enum mag_hl_tag {
    MAG_HL_NONE = 0,
    MAG_HL_KEYWORD = 1,
    MAG_HL_STRING = 2,
    MAG_HL_COMMENT = 3,
    MAG_HL_NUMBER = 4,
    MAG_HL_TYPE = 5,
    MAG_HL_FUNCTION = 6,
    MAG_HL_OPERATOR = 7,
    MAG_HL_DIAG_ERROR = 8,
    MAG_HL_DIAG_WARN = 9,
    MAG_HL_DIAG_INFO = 10,
    MAG_HL_DIFF_ADD = 11,
    MAG_HL_DIFF_DEL = 12
} mag_hl_tag;

typedef struct mag_bufmgr mag_bufmgr;
typedef struct mag_buffer mag_buffer;

typedef void (*mag_buf_doc_change_fn)(mag_buffer *buf,
                                      const ec_edit_delta *delta, void *ctx);
typedef void (*mag_buf_lifecycle_fn)(mag_buffer *buf, void *ctx);

struct mag_buffer {
    uint64_t id;
    mag_bufmgr *mgr;
    ec_doc *doc;
    ec_sel_set *sel;
    ec_view *view;
    ec_mark_set *marks;
    uint32_t sel_listener_id;
    uint32_t marks_listener_id;
    uint32_t doc_event_listener_id;
    char *path;
    uint64_t saved_rev;
    uint64_t last_used_tick;
    bool scratch;
    bool read_only;
    bool mmap_backed;
};

struct mag_bufmgr {
    mag_buffer **items;
    size_t count;
    size_t cap;
    uint64_t next_id;
    uint64_t tick;
    uint64_t current_id;
    size_t view_width;
    size_t view_height;
    mag_buf_doc_change_fn on_doc_change;
    mag_buf_lifecycle_fn on_buf_open;
    mag_buf_lifecycle_fn on_buf_save;
    void *hook_ctx;
};

mag_bufmgr *mag_bufmgr_create(size_t view_width, size_t view_height);
void mag_bufmgr_destroy(mag_bufmgr *mgr);

/* Creates a new empty buffer (or scratch buffer) and makes it current. */
mag_buffer *mag_bufmgr_new_empty(mag_bufmgr *mgr, const char *name,
                                 bool scratch);

/* Opens a file using mmap when possible (or returns an existing open buffer
 * matching the path). If the file does not exist, creates an empty buffer
 * bound to path. */
mag_status mag_bufmgr_open(mag_bufmgr *mgr, const char *path,
                           mag_buffer **out_buf);

/* Buffer lookup and counts. */
size_t mag_bufmgr_count(const mag_bufmgr *mgr);
mag_buffer *mag_bufmgr_current(const mag_bufmgr *mgr);
mag_buffer *mag_bufmgr_find_by_id(const mag_bufmgr *mgr, uint64_t id);
mag_buffer *mag_bufmgr_find_by_path(const mag_bufmgr *mgr, const char *path);

/* Switches current buffer and updates MRU recency. */
mag_status mag_bufmgr_switch(mag_bufmgr *mgr, uint64_t id);
mag_buffer *mag_bufmgr_switch_next(mag_bufmgr *mgr);
mag_buffer *mag_bufmgr_switch_prev(mag_bufmgr *mgr);
mag_buffer *mag_bufmgr_switch_alternate(mag_bufmgr *mgr);

/* Closes a buffer. Fails with MAG_ERR_DIRTY if unsaved and force == false. */
mag_status mag_bufmgr_close(mag_bufmgr *mgr, uint64_t id, bool force);

/* Writes up to cap buffer pointers sorted in MRU order (most recent first).
 * Returns total number of open buffers. */
size_t mag_bufmgr_list_mru(const mag_bufmgr *mgr, mag_buffer **out_bufs,
                           size_t cap);

/* Resizes all open buffer viewports. */
void mag_bufmgr_resize_views(mag_bufmgr *mgr, size_t width, size_t height);

/* Returns true if any non-scratch buffer has unsaved modifications. */
bool mag_bufmgr_has_dirty(const mag_bufmgr *mgr);

/* Per-buffer queries and atomic persistence. */
bool mag_buffer_is_dirty(const mag_buffer *buf);
const char *mag_buffer_display_name(const mag_buffer *buf);
mag_status mag_buffer_set_path(mag_buffer *buf, const char *path);
mag_status mag_buffer_save(mag_buffer *buf);
mag_status mag_buffer_save_as(mag_buffer *buf, const char *path);

#endif /* MAGNES_BUFFER_H */
