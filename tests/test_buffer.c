#include "buffer.h"
#include "test_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void make_tmp_file_path(char *out, size_t cap, const char *suffix) {
    snprintf(out, cap, "/tmp/magnes_test_%ld_%s", (long)getpid(), suffix);
}

static char *read_entire_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz < 0) {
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
    if (out_len != NULL) {
        *out_len = got;
    }
    return buf;
}

MAG_TEST(mmap_open_edit_atomic_save_and_dirty_tracking) {
    char path[256];
    make_tmp_file_path(path, sizeof(path), "mmap_save.txt");

    FILE *fp = fopen(path, "wb");
    MAG_ASSERT(fp != NULL);
    const char *initial = "alpha\nbeta\ngamma\n";
    fwrite(initial, 1, strlen(initial), fp);
    fclose(fp);
    MAG_ASSERT_EQ_INT(chmod(path, 0640), 0);

    mag_bufmgr *mgr = mag_bufmgr_create(80, 24);
    MAG_ASSERT(mgr != NULL);

    mag_buffer *buf = NULL;
    MAG_ASSERT_EQ_INT(mag_bufmgr_open(mgr, path, &buf), MAG_OK);
    MAG_ASSERT(buf != NULL);
    MAG_ASSERT(buf->mmap_backed);
    MAG_ASSERT(!mag_buffer_is_dirty(buf));
    MAG_ASSERT_EQ_SIZE(ec_doc_byte_len(buf->doc), strlen(initial));
    MAG_ASSERT_EQ_SIZE(ec_doc_line_count(buf->doc), 4);

    /* Re-opening the same path returns the same buffer without duplicating. */
    mag_buffer *again = NULL;
    MAG_ASSERT_EQ_INT(mag_bufmgr_open(mgr, path, &again), MAG_OK);
    MAG_ASSERT(again == buf);
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(mgr), 1);

    /* Edit triggers dirty state and shifts selection listener. */
    MAG_ASSERT_EQ_INT(ec_sel_set_single(buf->sel, 6, 6), EC_OK);
    MAG_ASSERT_EQ_INT(ec_doc_insert(buf->doc, 0, "0:", 2), EC_OK);
    MAG_ASSERT(mag_buffer_is_dirty(buf));
    MAG_ASSERT_EQ_SIZE(ec_sel_get(buf->sel, 0).head, 8);

    /* Closing a dirty buffer without force fails cleanly. */
    MAG_ASSERT_EQ_INT(mag_bufmgr_close(mgr, buf->id, false), MAG_ERR_DIRTY);
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(mgr), 1);

    /* Atomic save writes new inode, preserves mode, and clears dirty flag. */
    MAG_ASSERT_EQ_INT(mag_buffer_save(buf), MAG_OK);
    MAG_ASSERT(!mag_buffer_is_dirty(buf));

    size_t disk_len = 0;
    char *disk = read_entire_file(path, &disk_len);
    MAG_ASSERT(disk != NULL);
    MAG_ASSERT_STR_EQ(disk, "0:alpha\nbeta\ngamma\n");
    free(disk);

    struct stat st;
    MAG_ASSERT_EQ_INT(stat(path, &st), 0);
    MAG_ASSERT_EQ_INT((int)(st.st_mode & 0777), 0640);

    mag_bufmgr_destroy(mgr);
    (void)unlink(path);
}

MAG_TEST(open_nonexistent_and_empty_files) {
    char missing[256];
    char empty[256];
    make_tmp_file_path(missing, sizeof(missing), "does_not_exist.txt");
    make_tmp_file_path(empty, sizeof(empty), "empty.txt");
    (void)unlink(missing);

    FILE *fp = fopen(empty, "wb");
    MAG_ASSERT(fp != NULL);
    fclose(fp);

    mag_bufmgr *mgr = mag_bufmgr_create(100, 30);
    MAG_ASSERT(mgr != NULL);

    mag_buffer *b_missing = NULL;
    MAG_ASSERT_EQ_INT(mag_bufmgr_open(mgr, missing, &b_missing), MAG_OK);
    MAG_ASSERT(b_missing != NULL);
    MAG_ASSERT(!b_missing->mmap_backed);
    MAG_ASSERT(!mag_buffer_is_dirty(b_missing));
    MAG_ASSERT_EQ_SIZE(ec_doc_byte_len(b_missing->doc), 0);

    MAG_ASSERT_EQ_INT(ec_doc_insert(b_missing->doc, 0, "created!\n", 9), EC_OK);
    MAG_ASSERT_EQ_INT(mag_buffer_save(b_missing), MAG_OK);

    size_t len = 0;
    char *saved = read_entire_file(missing, &len);
    MAG_ASSERT(saved != NULL);
    MAG_ASSERT_STR_EQ(saved, "created!\n");
    free(saved);

    mag_buffer *b_empty = NULL;
    MAG_ASSERT_EQ_INT(mag_bufmgr_open(mgr, empty, &b_empty), MAG_OK);
    MAG_ASSERT(b_empty != NULL);
    MAG_ASSERT(!b_empty->mmap_backed);
    MAG_ASSERT_EQ_SIZE(ec_doc_byte_len(b_empty->doc), 0);

    mag_bufmgr_destroy(mgr);
    (void)unlink(missing);
    (void)unlink(empty);
}

MAG_TEST(mru_ordering_switching_and_close_fallback) {
    mag_bufmgr *mgr = mag_bufmgr_create(80, 24);
    MAG_ASSERT(mgr != NULL);

    mag_buffer *b1 = mag_bufmgr_new_empty(mgr, "one.c", false);
    mag_buffer *b2 = mag_bufmgr_new_empty(mgr, "two.c", false);
    mag_buffer *b3 = mag_bufmgr_new_empty(mgr, "three.c", false);
    MAG_ASSERT(b1 != NULL && b2 != NULL && b3 != NULL);
    MAG_ASSERT(mag_bufmgr_current(mgr) == b3);

    /* Touch b1 so MRU order becomes: b1, b3, b2. */
    MAG_ASSERT_EQ_INT(mag_bufmgr_switch(mgr, b1->id), MAG_OK);
    MAG_ASSERT(mag_bufmgr_current(mgr) == b1);

    mag_buffer *mru[4];
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_list_mru(mgr, mru, 4), 3);
    MAG_ASSERT(mru[0] == b1);
    MAG_ASSERT(mru[1] == b3);
    MAG_ASSERT(mru[2] == b2);

    /* Alternate buffer switches between b1 and b3. */
    MAG_ASSERT(mag_bufmgr_switch_alternate(mgr) == b3);
    MAG_ASSERT(mag_bufmgr_current(mgr) == b3);
    MAG_ASSERT(mag_bufmgr_switch_alternate(mgr) == b1);
    MAG_ASSERT(mag_bufmgr_current(mgr) == b1);

    /* Closing current buffer b1 falls back to most-recent remaining (b3). */
    MAG_ASSERT_EQ_INT(mag_bufmgr_close(mgr, b1->id, false), MAG_OK);
    MAG_ASSERT_EQ_SIZE(mag_bufmgr_count(mgr), 2);
    MAG_ASSERT(mag_bufmgr_current(mgr) == b3);

    /* Next/prev wrap cleanly. */
    MAG_ASSERT(mag_bufmgr_switch_next(mgr) == b2);
    MAG_ASSERT(mag_bufmgr_switch_prev(mgr) == b3);

    /* Scratch buffer closes cleanly even when modified. */
    mag_buffer *sc = mag_bufmgr_new_empty(mgr, NULL, true);
    MAG_ASSERT(sc != NULL);
    MAG_ASSERT_STR_EQ(mag_buffer_display_name(sc), "[scratch]");
    MAG_ASSERT_EQ_INT(ec_doc_insert(sc->doc, 0, "temp", 4), EC_OK);
    MAG_ASSERT(!mag_bufmgr_has_dirty(mgr));
    MAG_ASSERT_EQ_INT(mag_bufmgr_close(mgr, sc->id, false), MAG_OK);

    mag_bufmgr_destroy(mgr);
}

int main(void) {
    MAG_RUN_TEST(mmap_open_edit_atomic_save_and_dirty_tracking);
    MAG_RUN_TEST(open_nonexistent_and_empty_files);
    MAG_RUN_TEST(mru_ordering_switching_and_close_fallback);
    MAG_TEST_SUMMARY();
}
