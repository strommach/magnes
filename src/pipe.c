#include "pipe.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void mag_pipe_result_init(mag_pipe_result *res) {
    if (res == NULL) {
        return;
    }
    res->exit_code = -1;
    mag_strbuf_init(&res->stdout_buf);
    mag_strbuf_init(&res->stderr_buf);
}

void mag_pipe_result_free(mag_pipe_result *res) {
    if (res == NULL) {
        return;
    }
    mag_strbuf_free(&res->stdout_buf);
    mag_strbuf_free(&res->stderr_buf);
    res->exit_code = -1;
}

static mag_status set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return MAG_ERR_IO;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return MAG_ERR_IO;
    }
    return MAG_OK;
}

static void close_fd(int *fd) {
    if (*fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

mag_status mag_pipe_run(const char *shell_cmd, const char *stdin_data,
                        size_t stdin_len, mag_pipe_result *out_res) {
    if (shell_cmd == NULL || shell_cmd[0] == '\0' || out_res == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    mag_strbuf_clear(&out_res->stdout_buf);
    mag_strbuf_clear(&out_res->stderr_buf);
    out_res->exit_code = -1;

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};

    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        close_fd(&in_pipe[0]);
        close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]);
        close_fd(&out_pipe[1]);
        close_fd(&err_pipe[0]);
        close_fd(&err_pipe[1]);
        return MAG_ERR_IO;
    }

    /* Ignore SIGPIPE in parent so early child stdin closure yields EPIPE. */
    struct sigaction ign_sa;
    struct sigaction old_sa;
    memset(&ign_sa, 0, sizeof(ign_sa));
    ign_sa.sa_handler = SIG_IGN;
    sigemptyset(&ign_sa.sa_mask);
    bool sig_saved = (sigaction(SIGPIPE, &ign_sa, &old_sa) == 0);

    pid_t pid = fork();
    if (pid < 0) {
        close_fd(&in_pipe[0]);
        close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]);
        close_fd(&out_pipe[1]);
        close_fd(&err_pipe[0]);
        close_fd(&err_pipe[1]);
        if (sig_saved) {
            (void)sigaction(SIGPIPE, &old_sa, NULL);
        }
        return MAG_ERR_IO;
    }

    if (pid == 0) {
        /* Child process: wire stdin/stdout/stderr, restore SIGPIPE, exec sh. */
        struct sigaction dfl_sa;
        memset(&dfl_sa, 0, sizeof(dfl_sa));
        dfl_sa.sa_handler = SIG_DFL;
        sigemptyset(&dfl_sa.sa_mask);
        (void)sigaction(SIGPIPE, &dfl_sa, NULL);

        (void)dup2(in_pipe[0], STDIN_FILENO);
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        (void)dup2(err_pipe[1], STDERR_FILENO);

        close_fd(&in_pipe[0]);
        close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]);
        close_fd(&out_pipe[1]);
        close_fd(&err_pipe[0]);
        close_fd(&err_pipe[1]);

        char *const argv[] = {"sh", "-c", (char *)(uintptr_t)shell_cmd, NULL};
        (void)execvp("/bin/sh", argv);
        _exit(127);
    }

    /* Parent process: close child ends and multiplex with non-blocking poll. */
    close_fd(&in_pipe[0]);
    close_fd(&out_pipe[1]);
    close_fd(&err_pipe[1]);

    int in_fd = in_pipe[1];
    int out_fd = out_pipe[0];
    int err_fd = err_pipe[0];

    (void)set_nonblocking(in_fd);
    (void)set_nonblocking(out_fd);
    (void)set_nonblocking(err_fd);

    size_t stdin_written = 0;
    if (stdin_data == NULL || stdin_len == 0) {
        close_fd(&in_fd);
    }

    mag_status io_status = MAG_OK;
    char chunk[16384];

    while (out_fd >= 0 || err_fd >= 0) {
        struct pollfd pfds[3];
        nfds_t nfds = 0;
        int idx_in = -1;
        int idx_out = -1;
        int idx_err = -1;

        if (in_fd >= 0) {
            idx_in = (int)nfds;
            pfds[nfds].fd = in_fd;
            pfds[nfds].events = POLLOUT;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (out_fd >= 0) {
            idx_out = (int)nfds;
            pfds[nfds].fd = out_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (err_fd >= 0) {
            idx_err = (int)nfds;
            pfds[nfds].fd = err_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int rc = poll(pfds, nfds, -1);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            io_status = MAG_ERR_IO;
            break;
        }

        if (idx_in >= 0 && pfds[idx_in].revents != 0) {
            if (pfds[idx_in].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                close_fd(&in_fd);
            } else if (pfds[idx_in].revents & POLLOUT) {
                size_t rem = stdin_len - stdin_written;
                ssize_t nw = write(in_fd, stdin_data + stdin_written, rem);
                if (nw > 0) {
                    stdin_written += (size_t)nw;
                    if (stdin_written >= stdin_len) {
                        close_fd(&in_fd);
                    }
                } else if (nw < 0) {
                    if (errno == EPIPE) {
                        /* Child closed stdin early (e.g. head -n 1): fine. */
                        close_fd(&in_fd);
                    } else if (errno != EAGAIN && errno != EWOULDBLOCK &&
                               errno != EINTR) {
                        close_fd(&in_fd);
                    }
                }
            }
        }

        if (idx_out >= 0 && pfds[idx_out].revents != 0) {
            for (;;) {
                ssize_t nr = read(out_fd, chunk, sizeof(chunk));
                if (nr > 0) {
                    if (mag_strbuf_append(&out_res->stdout_buf, chunk,
                                          (size_t)nr) != MAG_OK) {
                        io_status = MAG_ERR_NOMEM;
                        close_fd(&out_fd);
                        break;
                    }
                } else if (nr == 0) {
                    close_fd(&out_fd);
                    break;
                } else {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    }
                    if (errno == EINTR) {
                        continue;
                    }
                    close_fd(&out_fd);
                    break;
                }
            }
        }

        if (idx_err >= 0 && pfds[idx_err].revents != 0) {
            for (;;) {
                ssize_t nr = read(err_fd, chunk, sizeof(chunk));
                if (nr > 0) {
                    if (mag_strbuf_append(&out_res->stderr_buf, chunk,
                                          (size_t)nr) != MAG_OK) {
                        io_status = MAG_ERR_NOMEM;
                        close_fd(&err_fd);
                        break;
                    }
                } else if (nr == 0) {
                    close_fd(&err_fd);
                    break;
                } else {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    }
                    if (errno == EINTR) {
                        continue;
                    }
                    close_fd(&err_fd);
                    break;
                }
            }
        }
    }

    close_fd(&in_fd);
    close_fd(&out_fd);
    close_fd(&err_fd);

    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) < 0) {
        if (errno != EINTR) {
            break;
        }
    }

    if (sig_saved) {
        (void)sigaction(SIGPIPE, &old_sa, NULL);
    }

    if (WIFEXITED(wstatus)) {
        out_res->exit_code = WEXITSTATUS(wstatus);
    } else if (WIFSIGNALED(wstatus)) {
        out_res->exit_code = 128 + WTERMSIG(wstatus);
    } else {
        out_res->exit_code = 1;
    }

    return io_status;
}

/* --------------------------------------------------------------------------
 * Editor Selection Extraction & Scratch Buffer Helpers
 * -------------------------------------------------------------------------- */

static ec_range target_range_for_cursor(const mag_editor *ed,
                                        const mag_buffer *buf, ec_cursor c,
                                        bool from_select) {
    ec_range r;
    if (!from_select) {
        ec_pos pos;
        if (ec_doc_byte_to_pos(buf->doc, c.head, &pos) == EC_OK &&
            ec_doc_line_range(buf->doc, pos.line, true, &r) == EC_OK) {
            return r;
        }
        r.start = 0;
        r.end = 0;
        return r;
    }

    r = ec_cursor_range(c);
    if (ed->select_linewise) {
        ec_pos ps;
        ec_pos pe;
        ec_range lrs;
        ec_range lre;
        if (ec_doc_byte_to_pos(buf->doc, r.start, &ps) == EC_OK &&
            ec_doc_byte_to_pos(buf->doc, r.end, &pe) == EC_OK &&
            ec_doc_line_range(buf->doc, ps.line, true, &lrs) == EC_OK &&
            ec_doc_line_range(buf->doc, pe.line, true, &lre) == EC_OK) {
            r.start = lrs.start;
            r.end = lre.end;
            return r;
        }
    }

    size_t total = ec_doc_byte_len(buf->doc);
    if (r.end < total) {
        r.end = ec_doc_next_char(buf->doc, r.end);
    }
    return r;
}

static void report_pipe_error(mag_editor *ed, int exit_code,
                              const mag_strbuf *stderr_buf) {
    if (stderr_buf != NULL && stderr_buf->len > 0 && stderr_buf->data != NULL) {
        char first_line[160];
        size_t n = 0;
        while (n < stderr_buf->len && n + 1 < sizeof(first_line) &&
               stderr_buf->data[n] != '\n' && stderr_buf->data[n] != '\r') {
            first_line[n] = stderr_buf->data[n];
            n++;
        }
        first_line[n] = '\0';
        mag_editor_set_status(ed, true, "pipe failed (exit %d): %s", exit_code,
                              first_line);
    } else {
        mag_editor_set_status(ed, true, "pipe failed (exit %d)", exit_code);
    }
}

static mag_status open_or_replace_scratch(mag_editor *ed, const char *name,
                                          const char *data, size_t len) {
    mag_buffer *sc = mag_bufmgr_find_by_path(ed->bufmgr, name);
    if (sc == NULL) {
        sc = mag_bufmgr_new_empty(ed->bufmgr, name, true);
        if (sc == NULL) {
            return MAG_ERR_NOMEM;
        }
    } else {
        (void)mag_bufmgr_switch(ed->bufmgr, sc->id);
        size_t cur_len = ec_doc_byte_len(sc->doc);
        if (cur_len > 0) {
            (void)ec_doc_delete(sc->doc, 0, cur_len);
        }
    }
    if (len > 0) {
        (void)ec_doc_insert(sc->doc, 0, data, len);
    }
    sc->saved_rev = ec_doc_revision(sc->doc);
    sc->scratch = true;
    (void)ec_sel_set_single(sc->sel, 0, 0);
    return MAG_OK;
}

/* --------------------------------------------------------------------------
 * Kakoune-Style Pipe Operations (|, !, <M-|>)
 * -------------------------------------------------------------------------- */

mag_status mag_pipe_filter_selections(mag_editor *ed, const char *shell_cmd) {
    if (ed == NULL || shell_cmd == NULL || shell_cmd[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return MAG_ERR_NOT_FOUND;
    }

    bool from_select = (ed->prompt_prev_mode == MAG_MODE_SELECT) ||
                       (ed->mode == MAG_MODE_SELECT);
    size_t sel_cnt = ec_sel_count(buf->sel);
    if (sel_cnt == 0) {
        return MAG_ERR_INVALID_ARG;
    }

    ec_range *ranges = (ec_range *)calloc(sel_cnt, sizeof(*ranges));
    mag_pipe_result *results =
        (mag_pipe_result *)calloc(sel_cnt, sizeof(*results));
    if (ranges == NULL || results == NULL) {
        free(ranges);
        free(results);
        return MAG_ERR_NOMEM;
    }
    for (size_t i = 0; i < sel_cnt; i++) {
        mag_pipe_result_init(&results[i]);
        ranges[i] = target_range_for_cursor(ed, buf, ec_sel_get(buf->sel, i),
                                            from_select);
    }

    /* Run shell command for every selection BEFORE mutating document.
     * If any invocation fails, abort cleanly without modifying text. */
    mag_status overall = MAG_OK;
    for (size_t i = 0; i < sel_cnt; i++) {
        size_t in_len = ranges[i].end - ranges[i].start;
        char *in_buf = NULL;
        if (in_len > 0) {
            in_buf = (char *)malloc(in_len);
            if (in_buf == NULL) {
                overall = MAG_ERR_NOMEM;
                break;
            }
            (void)ec_doc_copy(buf->doc, ranges[i].start, in_buf, in_len);
        }

        mag_status rst = mag_pipe_run(shell_cmd, in_buf, in_len, &results[i]);
        free(in_buf);

        if (rst != MAG_OK) {
            mag_editor_set_status(ed, true, "pipe I/O error");
            overall = rst;
            break;
        }
        if (results[i].exit_code != 0) {
            report_pipe_error(ed, results[i].exit_code, &results[i].stderr_buf);
            overall = MAG_ERR_IO;
            break;
        }
    }

    if (overall == MAG_OK) {
        if (ec_doc_tx_begin(buf->doc) != EC_OK) {
            overall = MAG_ERR_EDITCORE;
        } else {
            size_t total_out_bytes = 0;
            for (size_t i = sel_cnt; i > 0; i--) {
                size_t idx = i - 1;
                ec_range r = ranges[idx];
                const char *out_ptr = results[idx].stdout_buf.data
                                          ? results[idx].stdout_buf.data
                                          : "";
                size_t out_len = results[idx].stdout_buf.len;
                total_out_bytes += out_len;

                if (ec_doc_replace(buf->doc, r.start, r.end - r.start, out_ptr,
                                   out_len) != EC_OK) {
                    (void)ec_doc_tx_abort(buf->doc);
                    overall = MAG_ERR_EDITCORE;
                    break;
                }
            }
            if (overall == MAG_OK) {
                (void)ec_doc_tx_commit(buf->doc);
                ed->mode = MAG_MODE_NORMAL;
                ed->select_linewise = false;
                size_t head =
                    ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel)).head;
                (void)ec_sel_set_single(buf->sel, head, head);
                mag_editor_set_status(ed, false, "piped %zu selection%s (%zuB)",
                                      sel_cnt, sel_cnt == 1 ? "" : "s",
                                      total_out_bytes);
            }
        }
    }

    for (size_t i = 0; i < sel_cnt; i++) {
        mag_pipe_result_free(&results[i]);
    }
    free(results);
    free(ranges);
    return overall;
}

mag_status mag_pipe_insert_output(mag_editor *ed, const char *shell_cmd) {
    if (ed == NULL || shell_cmd == NULL || shell_cmd[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return MAG_ERR_NOT_FOUND;
    }

    mag_pipe_result res;
    mag_pipe_result_init(&res);
    mag_status st = mag_pipe_run(shell_cmd, NULL, 0, &res);
    if (st != MAG_OK) {
        mag_pipe_result_free(&res);
        mag_editor_set_status(ed, true, "pipe insert I/O error");
        return st;
    }
    if (res.exit_code != 0) {
        report_pipe_error(ed, res.exit_code, &res.stderr_buf);
        mag_pipe_result_free(&res);
        return MAG_ERR_IO;
    }

    size_t sel_cnt = ec_sel_count(buf->sel);
    const char *out_ptr = res.stdout_buf.data ? res.stdout_buf.data : "";
    size_t out_len = res.stdout_buf.len;

    if (out_len > 0 && sel_cnt > 0) {
        if (ec_doc_tx_begin(buf->doc) == EC_OK) {
            for (size_t i = sel_cnt; i > 0; i--) {
                size_t pos = ec_sel_get(buf->sel, i - 1).head;
                (void)ec_doc_insert(buf->doc, pos, out_ptr, out_len);
            }
            (void)ec_doc_tx_commit(buf->doc);
        }
    }

    ed->mode = MAG_MODE_NORMAL;
    ed->select_linewise = false;
    mag_editor_set_status(ed, false, "inserted %zuB from !%s", out_len,
                          shell_cmd);
    mag_pipe_result_free(&res);
    return MAG_OK;
}

mag_status mag_pipe_run_to_scratch(mag_editor *ed, const char *shell_cmd) {
    if (ed == NULL || shell_cmd == NULL || shell_cmd[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    mag_buffer *buf = mag_editor_current_buf(ed);
    if (buf == NULL) {
        return MAG_ERR_NOT_FOUND;
    }

    bool from_select = (ed->prompt_prev_mode == MAG_MODE_SELECT) ||
                       (ed->mode == MAG_MODE_SELECT);
    ec_cursor pcur = ec_sel_get(buf->sel, ec_sel_primary_index(buf->sel));
    ec_range r = target_range_for_cursor(ed, buf, pcur, from_select);

    size_t in_len = r.end - r.start;
    char *in_buf = NULL;
    if (in_len > 0) {
        in_buf = (char *)malloc(in_len);
        if (in_buf == NULL) {
            return MAG_ERR_NOMEM;
        }
        (void)ec_doc_copy(buf->doc, r.start, in_buf, in_len);
    }

    mag_pipe_result res;
    mag_pipe_result_init(&res);
    mag_status st = mag_pipe_run(shell_cmd, in_buf, in_len, &res);
    free(in_buf);

    if (st != MAG_OK) {
        mag_pipe_result_free(&res);
        mag_editor_set_status(ed, true, "pipe run I/O error");
        return st;
    }

    if (res.exit_code != 0) {
        report_pipe_error(ed, res.exit_code, &res.stderr_buf);
        if (res.stderr_buf.len > 0) {
            (void)open_or_replace_scratch(ed, "*shell*", res.stderr_buf.data,
                                          res.stderr_buf.len);
        }
        mag_pipe_result_free(&res);
        return MAG_ERR_IO;
    }

    /* Single short line -> status bar; multi-line/long -> *shell* scratch. */
    const char *out = res.stdout_buf.data ? res.stdout_buf.data : "";
    size_t len = res.stdout_buf.len;
    size_t trimmed = len;
    while (trimmed > 0 &&
           (out[trimmed - 1] == '\n' || out[trimmed - 1] == '\r')) {
        trimmed--;
    }

    bool multiline = (memchr(out, '\n', trimmed) != NULL) || trimmed > 80;
    if (multiline) {
        (void)open_or_replace_scratch(ed, "*shell*", out, len);
        mag_editor_set_status(ed, false, "*shell* (%zuB)", len);
    } else if (trimmed == 0) {
        mag_editor_set_status(ed, false, "shell command completed (no output)");
    } else {
        mag_editor_set_status(ed, false, "%.*s", (int)trimmed, out);
    }

    mag_pipe_result_free(&res);
    return MAG_OK;
}

mag_status mag_pipe_exec_command(mag_editor *ed, const char *shell_cmd,
                                 const char *scratch_name,
                                 bool always_open_scratch) {
    if (ed == NULL || shell_cmd == NULL || shell_cmd[0] == '\0') {
        return MAG_ERR_INVALID_ARG;
    }
    const char *buf_name =
        (scratch_name != NULL && scratch_name[0] != '\0') ? scratch_name
                                                          : "*shell*";

    mag_pipe_result res;
    mag_pipe_result_init(&res);
    mag_status st = mag_pipe_run(shell_cmd, NULL, 0, &res);
    if (st != MAG_OK) {
        mag_pipe_result_free(&res);
        mag_editor_set_status(ed, true, "command I/O error");
        return st;
    }

    mag_strbuf combined;
    mag_strbuf_init(&combined);
    (void)mag_strbuf_append_fmt(&combined, "$ %s\n", shell_cmd);
    if (res.stdout_buf.len > 0 && res.stdout_buf.data != NULL) {
        (void)mag_strbuf_append(&combined, res.stdout_buf.data,
                                res.stdout_buf.len);
        if (res.stdout_buf.data[res.stdout_buf.len - 1] != '\n') {
            (void)mag_strbuf_append_str(&combined, "\n");
        }
    }
    if (res.stderr_buf.len > 0 && res.stderr_buf.data != NULL) {
        (void)mag_strbuf_append(&combined, res.stderr_buf.data,
                                res.stderr_buf.len);
        if (res.stderr_buf.data[res.stderr_buf.len - 1] != '\n') {
            (void)mag_strbuf_append_str(&combined, "\n");
        }
    }
    if (res.exit_code != 0) {
        (void)mag_strbuf_append_fmt(&combined, "[exit %d]\n", res.exit_code);
    }

    /* Check if output is short single-line stdout with exit 0. */
    const char *out = res.stdout_buf.data ? res.stdout_buf.data : "";
    size_t trimmed = res.stdout_buf.len;
    while (trimmed > 0 &&
           (out[trimmed - 1] == '\n' || out[trimmed - 1] == '\r')) {
        trimmed--;
    }
    bool multiline = (memchr(out, '\n', trimmed) != NULL) || trimmed > 80 ||
                     res.stderr_buf.len > 0;

    if (always_open_scratch || multiline || res.exit_code != 0) {
        (void)open_or_replace_scratch(
            ed, buf_name, combined.data ? combined.data : "", combined.len);
        if (res.exit_code != 0) {
            mag_editor_set_status(ed, true, "%s: exited %d", buf_name,
                                  res.exit_code);
        } else {
            mag_editor_set_status(ed, false, "%s: exited 0 (%zuB)", buf_name,
                                  res.stdout_buf.len + res.stderr_buf.len);
        }
    } else if (trimmed == 0) {
        mag_editor_set_status(ed, false, "exited 0 (no output)");
    } else {
        mag_editor_set_status(ed, false, "%.*s", (int)trimmed, out);
    }

    mag_strbuf_free(&combined);
    mag_status ret = (res.exit_code == 0) ? MAG_OK : MAG_ERR_IO;
    mag_pipe_result_free(&res);
    return ret;
}

static mag_status editor_shell_dispatch(mag_editor *ed, const char *shell_cmd,
                                        const char *scratch_name,
                                        bool always_open_scratch, void *ctx) {
    (void)ctx;
    return mag_pipe_exec_command(ed, shell_cmd, scratch_name,
                                 always_open_scratch);
}

static mag_status editor_pipe_dispatch(mag_editor *ed, mag_prompt_kind kind,
                                       const char *shell_cmd, void *ctx) {
    (void)ctx;
    if (shell_cmd == NULL || shell_cmd[0] == '\0') {
        return MAG_OK;
    }
    if (kind == MAG_PROMPT_PIPE_FILTER) {
        return mag_pipe_filter_selections(ed, shell_cmd);
    }
    if (kind == MAG_PROMPT_PIPE_INSERT) {
        return mag_pipe_insert_output(ed, shell_cmd);
    }
    if (kind == MAG_PROMPT_PIPE_RUN) {
        return mag_pipe_run_to_scratch(ed, shell_cmd);
    }
    return MAG_ERR_INVALID_ARG;
}

void mag_pipe_attach(mag_editor *ed) {
    if (ed == NULL) {
        return;
    }
    ed->pipe_handler = editor_pipe_dispatch;
    ed->pipe_ctx = NULL;
    ed->shell_handler = editor_shell_dispatch;
    ed->shell_ctx = NULL;
}
