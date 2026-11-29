#include "buffer.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static char *mag_strdup(const char *s) {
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

static void mag_munmap_release(void *ctx, const char *data, size_t len) {
    (void)ctx;
    if (data != NULL && len > 0) {
        (void)munmap((void *)(uintptr_t)data, len);
    }
}

static void mag_sel_change_cb(void *ctx, const ec_doc *doc,
                              const ec_edit_delta *delta) {
    (void)doc;
    ec_sel_apply_delta((ec_sel_set *)ctx, delta);
}

static void mag_marks_change_cb(void *ctx, const ec_doc *doc,
                                const ec_edit_delta *delta) {
    (void)doc;
    ec_marks_apply_delta((ec_mark_set *)ctx, delta);
}

static void mag_doc_event_cb(void *ctx, const ec_doc *doc,
                             const ec_edit_delta *delta) {
    (void)doc;
    mag_buffer *buf = (mag_buffer *)ctx;
    if (buf != NULL && buf->mgr != NULL && buf->mgr->on_doc_change != NULL) {
        buf->mgr->on_doc_change(buf, delta, buf->mgr->hook_ctx);
    }
}

static void mag_buffer_destroy(mag_buffer *buf) {
    if (buf == NULL) {
        return;
    }
    if (buf->doc != NULL) {
        if (buf->sel_listener_id != 0) {
            (void)ec_doc_remove_change_listener(buf->doc, buf->sel_listener_id);
        }
        if (buf->marks_listener_id != 0) {
            (void)ec_doc_remove_change_listener(buf->doc,
                                                buf->marks_listener_id);
        }
        if (buf->doc_event_listener_id != 0) {
            (void)ec_doc_remove_change_listener(buf->doc,
                                                buf->doc_event_listener_id);
        }
    }
    ec_view_destroy(buf->view);
    ec_marks_destroy(buf->marks);
    ec_sel_destroy(buf->sel);
    ec_doc_destroy(buf->doc);
    free(buf->path);
    free(buf);
}

static mag_buffer *mag_buffer_create_internal(mag_bufmgr *mgr, ec_doc *doc,
                                              const char *path, bool scratch,
                                              bool mmap_backed) {
    mag_buffer *buf = (mag_buffer *)calloc(1, sizeof(*buf));
    if (buf == NULL) {
        ec_doc_destroy(doc);
        return NULL;
    }

    buf->mgr = mgr;
    buf->doc = doc;
    buf->sel = ec_sel_create(NULL);
    buf->marks = ec_marks_create(NULL);
    buf->view = ec_view_create(doc, mgr->view_width, mgr->view_height);
    if (buf->sel == NULL || buf->marks == NULL || buf->view == NULL) {
        mag_buffer_destroy(buf);
        return NULL;
    }

    if (path != NULL) {
        buf->path = mag_strdup(path);
        if (buf->path == NULL) {
            mag_buffer_destroy(buf);
            return NULL;
        }
    }

    if (ec_doc_add_change_listener(buf->doc, mag_sel_change_cb, buf->sel,
                                   &buf->sel_listener_id) != EC_OK ||
        ec_doc_add_change_listener(buf->doc, mag_marks_change_cb, buf->marks,
                                   &buf->marks_listener_id) != EC_OK ||
        ec_doc_add_change_listener(buf->doc, mag_doc_event_cb, buf,
                                   &buf->doc_event_listener_id) != EC_OK) {
        mag_buffer_destroy(buf);
        return NULL;
    }

    buf->id = ++mgr->next_id;
    buf->saved_rev = ec_doc_revision(buf->doc);
    buf->last_used_tick = ++mgr->tick;
    buf->scratch = scratch;
    buf->read_only = false;
    buf->mmap_backed = mmap_backed;
    return buf;
}

static mag_status mag_bufmgr_append(mag_bufmgr *mgr, mag_buffer *buf) {
    if (mgr->count == mgr->cap) {
        size_t new_cap = mgr->cap == 0 ? 8 : mgr->cap * 2;
        mag_buffer **next =
            (mag_buffer **)realloc(mgr->items, new_cap * sizeof(*next));
        if (next == NULL) {
            return MAG_ERR_NOMEM;
        }
        mgr->items = next;
        mgr->cap = new_cap;
    }
    mgr->items[mgr->count++] = buf;
    mgr->current_id = buf->id;
    return MAG_OK;
}

static int mag_find_index_by_id(const mag_bufmgr *mgr, uint64_t id) {
    if (mgr == NULL || id == 0) {
        return -1;
    }
    for (size_t i = 0; i < mgr->count; i++) {
        if (mgr->items[i]->id == id) {
            return (int)i;
        }
    }
    return -1;
}

static mag_status mag_read_fd_all(int fd, char **out_data, size_t *out_len) {
    size_t cap = 4096;
    size_t len = 0;
    char *buf = (char *)malloc(cap);
    if (buf == NULL) {
        return MAG_ERR_NOMEM;
    }

    for (;;) {
        if (len == cap) {
            size_t next_cap = cap * 2;
            char *next = (char *)realloc(buf, next_cap);
            if (next == NULL) {
                free(buf);
                return MAG_ERR_NOMEM;
            }
            buf = next;
            cap = next_cap;
        }
        ssize_t n = read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            return MAG_ERR_IO;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }

    *out_data = buf;
    *out_len = len;
    return MAG_OK;
}

mag_bufmgr *mag_bufmgr_create(size_t view_width, size_t view_height) {
    mag_bufmgr *mgr = (mag_bufmgr *)calloc(1, sizeof(*mgr));
    if (mgr == NULL) {
        return NULL;
    }
    mgr->view_width = view_width > 0 ? view_width : 80;
    mgr->view_height = view_height > 0 ? view_height : 24;
    return mgr;
}

void mag_bufmgr_destroy(mag_bufmgr *mgr) {
    if (mgr == NULL) {
        return;
    }
    for (size_t i = 0; i < mgr->count; i++) {
        mag_buffer_destroy(mgr->items[i]);
    }
    free(mgr->items);
    free(mgr);
}

mag_buffer *mag_bufmgr_new_empty(mag_bufmgr *mgr, const char *name,
                                 bool scratch) {
    if (mgr == NULL) {
        return NULL;
    }
    ec_doc *doc = ec_doc_create(NULL);
    if (doc == NULL) {
        return NULL;
    }
    mag_buffer *buf =
        mag_buffer_create_internal(mgr, doc, name, scratch, false);
    if (buf == NULL) {
        return NULL;
    }
    if (mag_bufmgr_append(mgr, buf) != MAG_OK) {
        mag_buffer_destroy(buf);
        return NULL;
    }
    return buf;
}

mag_status mag_bufmgr_open(mag_bufmgr *mgr, const char *path,
                           mag_buffer **out_buf) {
    if (mgr == NULL || path == NULL || path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }

    mag_buffer *existing = mag_bufmgr_find_by_path(mgr, path);
    if (existing != NULL) {
        existing->last_used_tick = ++mgr->tick;
        mgr->current_id = existing->id;
        if (out_buf != NULL) {
            *out_buf = existing;
        }
        return MAG_OK;
    }

    int fd = open(path, O_RDONLY);
    ec_doc *doc = NULL;
    bool mmap_backed = false;

    if (fd < 0) {
        if (errno != ENOENT) {
            return MAG_ERR_IO;
        }
        doc = ec_doc_create(NULL);
        if (doc == NULL) {
            return MAG_ERR_NOMEM;
        }
    } else {
        struct stat st;
        if (fstat(fd, &st) != 0) {
            close(fd);
            return MAG_ERR_IO;
        }
        if (S_ISDIR(st.st_mode)) {
            close(fd);
            return MAG_ERR_INVALID_ARG;
        }

        if (S_ISREG(st.st_mode) && st.st_size == 0) {
            close(fd);
            doc = ec_doc_create(NULL);
            if (doc == NULL) {
                return MAG_ERR_NOMEM;
            }
        } else if (S_ISREG(st.st_mode) && st.st_size > 0) {
            size_t file_size = (size_t)st.st_size;
            void *mapped =
                mmap(NULL, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
            if (mapped != MAP_FAILED) {
                close(fd);
                doc = ec_doc_create_borrowed(NULL, (const char *)mapped,
                                             file_size, mag_munmap_release,
                                             NULL);
                if (doc == NULL) {
                    (void)munmap(mapped, file_size);
                    return MAG_ERR_NOMEM;
                }
                mmap_backed = true;
            } else {
                char *data = NULL;
                size_t len = 0;
                mag_status rst = mag_read_fd_all(fd, &data, &len);
                close(fd);
                if (rst != MAG_OK) {
                    return rst;
                }
                doc = ec_doc_create_from_bytes(NULL, data, len);
                free(data);
                if (doc == NULL) {
                    return MAG_ERR_NOMEM;
                }
            }
        } else {
            char *data = NULL;
            size_t len = 0;
            mag_status rst = mag_read_fd_all(fd, &data, &len);
            close(fd);
            if (rst != MAG_OK) {
                return rst;
            }
            doc = ec_doc_create_from_bytes(NULL, data, len);
            free(data);
            if (doc == NULL) {
                return MAG_ERR_NOMEM;
            }
        }
    }

    mag_buffer *buf =
        mag_buffer_create_internal(mgr, doc, path, false, mmap_backed);
    if (buf == NULL) {
        return MAG_ERR_NOMEM;
    }

    mag_status ast = mag_bufmgr_append(mgr, buf);
    if (ast != MAG_OK) {
        mag_buffer_destroy(buf);
        return ast;
    }

    if (out_buf != NULL) {
        *out_buf = buf;
    }
    if (mgr->on_buf_open != NULL) {
        mgr->on_buf_open(buf, mgr->hook_ctx);
    }
    return MAG_OK;
}

size_t mag_bufmgr_count(const mag_bufmgr *mgr) {
    return mgr != NULL ? mgr->count : 0;
}

mag_buffer *mag_bufmgr_current(const mag_bufmgr *mgr) {
    if (mgr == NULL || mgr->count == 0) {
        return NULL;
    }
    int idx = mag_find_index_by_id(mgr, mgr->current_id);
    return idx >= 0 ? mgr->items[(size_t)idx] : NULL;
}

mag_buffer *mag_bufmgr_find_by_id(const mag_bufmgr *mgr, uint64_t id) {
    int idx = mag_find_index_by_id(mgr, id);
    return idx >= 0 ? mgr->items[(size_t)idx] : NULL;
}

mag_buffer *mag_bufmgr_find_by_path(const mag_bufmgr *mgr, const char *path) {
    if (mgr == NULL || path == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < mgr->count; i++) {
        if (mgr->items[i]->path != NULL &&
            strcmp(mgr->items[i]->path, path) == 0) {
            return mgr->items[i];
        }
    }
    return NULL;
}

mag_status mag_bufmgr_switch(mag_bufmgr *mgr, uint64_t id) {
    int idx = mag_find_index_by_id(mgr, id);
    if (idx < 0) {
        return MAG_ERR_NOT_FOUND;
    }
    mgr->items[(size_t)idx]->last_used_tick = ++mgr->tick;
    mgr->current_id = id;
    return MAG_OK;
}

mag_buffer *mag_bufmgr_switch_next(mag_bufmgr *mgr) {
    if (mgr == NULL || mgr->count == 0) {
        return NULL;
    }
    int idx = mag_find_index_by_id(mgr, mgr->current_id);
    size_t next = idx < 0 ? 0 : ((size_t)idx + 1) % mgr->count;
    mgr->items[next]->last_used_tick = ++mgr->tick;
    mgr->current_id = mgr->items[next]->id;
    return mgr->items[next];
}

mag_buffer *mag_bufmgr_switch_prev(mag_bufmgr *mgr) {
    if (mgr == NULL || mgr->count == 0) {
        return NULL;
    }
    int idx = mag_find_index_by_id(mgr, mgr->current_id);
    size_t prev =
        idx <= 0 ? (mgr->count - 1) : ((size_t)idx - 1);
    mgr->items[prev]->last_used_tick = ++mgr->tick;
    mgr->current_id = mgr->items[prev]->id;
    return mgr->items[prev];
}

mag_buffer *mag_bufmgr_switch_alternate(mag_bufmgr *mgr) {
    if (mgr == NULL || mgr->count < 2) {
        return mag_bufmgr_current(mgr);
    }
    mag_buffer *best = NULL;
    for (size_t i = 0; i < mgr->count; i++) {
        mag_buffer *b = mgr->items[i];
        if (b->id == mgr->current_id) {
            continue;
        }
        if (best == NULL || b->last_used_tick > best->last_used_tick) {
            best = b;
        }
    }
    if (best != NULL) {
        best->last_used_tick = ++mgr->tick;
        mgr->current_id = best->id;
    }
    return best;
}

mag_status mag_bufmgr_close(mag_bufmgr *mgr, uint64_t id, bool force) {
    int idx = mag_find_index_by_id(mgr, id);
    if (idx < 0) {
        return MAG_ERR_NOT_FOUND;
    }
    mag_buffer *target = mgr->items[(size_t)idx];
    if (!force && !target->scratch && mag_buffer_is_dirty(target)) {
        return MAG_ERR_DIRTY;
    }

    bool was_current = (target->id == mgr->current_id);
    mag_buffer_destroy(target);

    for (size_t i = (size_t)idx + 1; i < mgr->count; i++) {
        mgr->items[i - 1] = mgr->items[i];
    }
    mgr->count--;

    if (was_current) {
        mag_buffer *best = NULL;
        for (size_t i = 0; i < mgr->count; i++) {
            if (best == NULL ||
                mgr->items[i]->last_used_tick > best->last_used_tick) {
                best = mgr->items[i];
            }
        }
        mgr->current_id = best != NULL ? best->id : 0;
    }
    return MAG_OK;
}

static int mag_mru_cmp(const void *a, const void *b) {
    const mag_buffer *ba = *(const mag_buffer *const *)a;
    const mag_buffer *bb = *(const mag_buffer *const *)b;
    if (ba->last_used_tick > bb->last_used_tick) {
        return -1;
    }
    if (ba->last_used_tick < bb->last_used_tick) {
        return 1;
    }
    return 0;
}

size_t mag_bufmgr_list_mru(const mag_bufmgr *mgr, mag_buffer **out_bufs,
                           size_t cap) {
    if (mgr == NULL || mgr->count == 0) {
        return 0;
    }
    if (out_bufs == NULL || cap == 0) {
        return mgr->count;
    }

    mag_buffer **sorted =
        (mag_buffer **)malloc(mgr->count * sizeof(*sorted));
    if (sorted == NULL) {
        return 0;
    }
    memcpy(sorted, mgr->items, mgr->count * sizeof(*sorted));
    qsort(sorted, mgr->count, sizeof(*sorted), mag_mru_cmp);

    size_t n = mgr->count < cap ? mgr->count : cap;
    memcpy(out_bufs, sorted, n * sizeof(*out_bufs));
    free(sorted);
    return mgr->count;
}

void mag_bufmgr_resize_views(mag_bufmgr *mgr, size_t width, size_t height) {
    if (mgr == NULL) {
        return;
    }
    mgr->view_width = width > 0 ? width : 1;
    mgr->view_height = height > 0 ? height : 1;
    for (size_t i = 0; i < mgr->count; i++) {
        ec_view_resize(mgr->items[i]->view, mgr->view_width, mgr->view_height);
    }
}

bool mag_bufmgr_has_dirty(const mag_bufmgr *mgr) {
    if (mgr == NULL) {
        return false;
    }
    for (size_t i = 0; i < mgr->count; i++) {
        if (!mgr->items[i]->scratch && mag_buffer_is_dirty(mgr->items[i])) {
            return true;
        }
    }
    return false;
}

bool mag_buffer_is_dirty(const mag_buffer *buf) {
    if (buf == NULL || buf->doc == NULL) {
        return false;
    }
    return ec_doc_revision(buf->doc) != buf->saved_rev;
}

const char *mag_buffer_display_name(const mag_buffer *buf) {
    if (buf == NULL) {
        return "[none]";
    }
    if (buf->path != NULL && buf->path[0] != '\0') {
        return buf->path;
    }
    return buf->scratch ? "[scratch]" : "[No Name]";
}

mag_status mag_buffer_set_path(mag_buffer *buf, const char *path) {
    if (buf == NULL || path == NULL || path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    char *copy = mag_strdup(path);
    if (copy == NULL) {
        return MAG_ERR_NOMEM;
    }
    free(buf->path);
    buf->path = copy;
    buf->scratch = false;
    return MAG_OK;
}

static mag_status mag_write_all(int fd, const char *data, size_t len) {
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

static char *mag_build_tmp_template(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *suffix = ".mag-tmp-XXXXXX";
    size_t suffix_len = strlen(suffix);
    size_t dir_len = slash != NULL ? (size_t)(slash - path + 1) : 0;

    char *tmpl = (char *)malloc(dir_len + suffix_len + 1);
    if (tmpl == NULL) {
        return NULL;
    }
    if (dir_len > 0) {
        memcpy(tmpl, path, dir_len);
    }
    memcpy(tmpl + dir_len, suffix, suffix_len + 1);
    return tmpl;
}

mag_status mag_buffer_save_as(mag_buffer *buf, const char *path) {
    if (buf == NULL || buf->doc == NULL || path == NULL || path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }

    mode_t mode = 0644;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        mode = st.st_mode & 0777;
    }

    char *tmp_path = mag_build_tmp_template(path);
    if (tmp_path == NULL) {
        return MAG_ERR_NOMEM;
    }

    int fd = mkstemp(tmp_path);
    if (fd < 0) {
        free(tmp_path);
        return MAG_ERR_IO;
    }

    size_t total = ec_doc_byte_len(buf->doc);
    ec_chunk_iter it;
    if (ec_doc_iter_init(buf->doc, 0, total, &it) != EC_OK) {
        close(fd);
        (void)unlink(tmp_path);
        free(tmp_path);
        return MAG_ERR_EDITCORE;
    }

    ec_slice slice;
    while (ec_doc_iter_next(&it, &slice)) {
        if (slice.len > 0) {
            mag_status wst = mag_write_all(fd, slice.ptr, slice.len);
            if (wst != MAG_OK) {
                close(fd);
                (void)unlink(tmp_path);
                free(tmp_path);
                return wst;
            }
        }
    }

    if (fchmod(fd, mode) != 0 || fsync(fd) != 0 || close(fd) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return MAG_ERR_IO;
    }

    if (rename(tmp_path, path) != 0) {
        (void)unlink(tmp_path);
        free(tmp_path);
        return MAG_ERR_IO;
    }
    free(tmp_path);

    if (buf->path == NULL || strcmp(buf->path, path) != 0) {
        mag_status pst = mag_buffer_set_path(buf, path);
        if (pst != MAG_OK) {
            return pst;
        }
    }
    buf->saved_rev = ec_doc_revision(buf->doc);
    buf->scratch = false;
    if (buf->mgr != NULL && buf->mgr->on_buf_save != NULL) {
        buf->mgr->on_buf_save(buf, buf->mgr->hook_ctx);
    }
    return MAG_OK;
}

mag_status mag_buffer_save(mag_buffer *buf) {
    if (buf == NULL || buf->path == NULL || buf->path[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    return mag_buffer_save_as(buf, buf->path);
}
