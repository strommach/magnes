#include "nav.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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

bool mag_nav_parse_buffer_choice(const char *fzf_output, uint64_t *out_id,
                                 bool *out_delete) {
    if (out_id != NULL) {
        *out_id = 0;
    }
    if (out_delete != NULL) {
        *out_delete = false;
    }
    if (fzf_output == NULL || fzf_output[0] == '\0') {
        return false;
    }

    /* With --expect=ctrl-d, line 1 is key ("ctrl-d" or ""), line 2 is entry. */
    const char *nl = strchr(fzf_output, '\n');
    const char *entry = fzf_output;
    bool del = false;

    if (nl != NULL) {
        size_t key_len = (size_t)(nl - fzf_output);
        if (key_len == 6 && strncmp(fzf_output, "ctrl-d", 6) == 0) {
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
 * Interactive TTY Subprocess Runner (fzf / rg handoff)
 * -------------------------------------------------------------------------- */

static void close_fd(int *fd) {
    if (*fd >= 0) {
        (void)close(*fd);
        *fd = -1;
    }
}

static void set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

static mag_status run_tty_picker(mag_nav_ctx *ctx, const char *shell_cmd,
                                 const char *stdin_data, size_t stdin_len,
                                 mag_strbuf *out_selected, int *out_exit_code) {
    if (ctx != NULL && ctx->custom_picker != NULL) {
        return ctx->custom_picker(shell_cmd, stdin_data, stdin_len,
                                  out_selected, out_exit_code, ctx->custom_ctx);
    }

    mag_strbuf_clear(out_selected);
    *out_exit_code = -1;

    if (ctx != NULL && ctx->term != NULL) {
        (void)mag_term_suspend(ctx->term);
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    bool has_stdin = (stdin_data != NULL);

    if (pipe(out_pipe) != 0 || (has_stdin && pipe(in_pipe) != 0)) {
        close_fd(&in_pipe[0]);
        close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]);
        close_fd(&out_pipe[1]);
        if (ctx != NULL && ctx->term != NULL) {
            (void)mag_term_resume(ctx->term);
        }
        return MAG_ERR_IO;
    }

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
        if (sig_saved) {
            (void)sigaction(SIGPIPE, &old_sa, NULL);
        }
        if (ctx != NULL && ctx->term != NULL) {
            (void)mag_term_resume(ctx->term);
        }
        return MAG_ERR_IO;
    }

    if (pid == 0) {
        struct sigaction dfl_sa;
        memset(&dfl_sa, 0, sizeof(dfl_sa));
        dfl_sa.sa_handler = SIG_DFL;
        sigemptyset(&dfl_sa.sa_mask);
        (void)sigaction(SIGPIPE, &dfl_sa, NULL);

        if (has_stdin) {
            (void)dup2(in_pipe[0], STDIN_FILENO);
        }
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        /* Keep STDERR connected to the controlling TTY so fzf renders its UI. */

        close_fd(&in_pipe[0]);
        close_fd(&in_pipe[1]);
        close_fd(&out_pipe[0]);
        close_fd(&out_pipe[1]);

        char *const argv[] = {"sh", "-c", (char *)(uintptr_t)shell_cmd, NULL};
        (void)execvp("/bin/sh", argv);
        _exit(127);
    }

    close_fd(&in_pipe[0]);
    close_fd(&out_pipe[1]);

    int in_fd = has_stdin ? in_pipe[1] : -1;
    int out_fd = out_pipe[0];
    if (in_fd >= 0) {
        set_nonblock(in_fd);
        if (stdin_len == 0) {
            close_fd(&in_fd);
        }
    }
    set_nonblock(out_fd);

    size_t written = 0;
    char chunk[4096];
    mag_status io_st = MAG_OK;

    while (out_fd >= 0) {
        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int idx_in = -1;
        int idx_out = -1;

        if (in_fd >= 0) {
            idx_in = (int)nfds;
            pfds[nfds].fd = in_fd;
            pfds[nfds].events = POLLOUT;
            pfds[nfds].revents = 0;
            nfds++;
        }
        idx_out = (int)nfds;
        pfds[nfds].fd = out_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;

        int rc = poll(pfds, nfds, -1);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            io_st = MAG_ERR_IO;
            break;
        }

        if (idx_in >= 0 && pfds[idx_in].revents != 0) {
            if (pfds[idx_in].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                close_fd(&in_fd);
            } else if (pfds[idx_in].revents & POLLOUT) {
                ssize_t nw = write(in_fd, stdin_data + written,
                                   stdin_len - written);
                if (nw > 0) {
                    written += (size_t)nw;
                    if (written >= stdin_len) {
                        close_fd(&in_fd);
                    }
                } else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK &&
                           errno != EINTR) {
                    close_fd(&in_fd);
                }
            }
        }

        if (idx_out >= 0 && pfds[idx_out].revents != 0) {
            for (;;) {
                ssize_t nr = read(out_fd, chunk, sizeof(chunk));
                if (nr > 0) {
                    if (mag_strbuf_append(out_selected, chunk, (size_t)nr) !=
                        MAG_OK) {
                        io_st = MAG_ERR_NOMEM;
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
    }

    close_fd(&in_fd);
    close_fd(&out_fd);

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
        *out_exit_code = WEXITSTATUS(wstatus);
    } else if (WIFSIGNALED(wstatus)) {
        *out_exit_code = 128 + WTERMSIG(wstatus);
    } else {
        *out_exit_code = 1;
    }

    /* Resume raw terminal mode & force clean full redraw. */
    if (ctx != NULL && ctx->term != NULL) {
        (void)mag_term_resume(ctx->term);
        if (ctx->screen != NULL) {
            size_t w = 80;
            size_t h = 24;
            (void)mag_term_get_size(ctx->term, &w, &h);
            (void)mag_screen_resize(ctx->screen, w, h);
        }
    }
    if (ctx != NULL && ctx->renderer != NULL) {
        mag_renderer_invalidate(ctx->renderer);
    }

    return io_st;
}

static bool handle_fzf_exit(mag_editor *ed, int exit_code) {
    if (exit_code == 0) {
        return true;
    }
    if (exit_code == 130 || exit_code == 1) {
        mag_editor_set_status(ed, false, "");
        return false;
    }
    if (exit_code == 127) {
        mag_editor_set_status(ed, true, "fzf or rg not found in PATH");
        return false;
    }
    mag_editor_set_status(ed, true, "picker exited with status %d", exit_code);
    return false;
}

/* --------------------------------------------------------------------------
 * Public Navigation Commands (<Space>f, <Space>/, <Space>b)
 * -------------------------------------------------------------------------- */

mag_status mag_nav_find_files(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    const char *cmd =
        "(command -v rg >/dev/null 2>&1 && rg --files --hidden --glob '!.git' "
        "|| find . -type f -not -path '*/.*' | sed 's|^\\./||') "
        "| fzf --prompt='files> ' --layout=reverse --height=100% --border=rounded";

    mag_strbuf out;
    mag_strbuf_init(&out);
    int code = -1;
    mag_status st = run_tty_picker(ctx, cmd, NULL, 0, &out, &code);
    if (st != MAG_OK) {
        mag_strbuf_free(&out);
        mag_editor_set_status(ed, true, "file finder failed");
        return st;
    }

    if (!handle_fzf_exit(ed, code) || out.data == NULL || out.len == 0) {
        mag_strbuf_free(&out);
        return MAG_OK;
    }

    size_t clean_len = trim_trailing_newlines(out.data, out.len);
    out.data[clean_len] = '\0';
    st = mag_nav_open_location(ed, out.data, 0, 0);
    mag_strbuf_free(&out);
    return st;
}

mag_status mag_nav_live_grep(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    const char *cmd =
        "fzf --disabled --ansi --delimiter : --prompt='grep> ' "
        "--layout=reverse --height=100% --border=rounded "
        "--bind 'start:reload:rg --vimgrep --smart-case --color=never -- {q} || true' "
        "--bind 'change:reload:rg --vimgrep --smart-case --color=never -- {q} || true'";

    mag_strbuf out;
    mag_strbuf_init(&out);
    int code = -1;
    mag_status st = run_tty_picker(ctx, cmd, NULL, 0, &out, &code);
    if (st != MAG_OK) {
        mag_strbuf_free(&out);
        mag_editor_set_status(ed, true, "live grep failed");
        return st;
    }

    if (!handle_fzf_exit(ed, code) || out.data == NULL || out.len == 0) {
        mag_strbuf_free(&out);
        return MAG_OK;
    }

    char path[1024];
    size_t line = 1;
    size_t col = 1;
    if (!mag_nav_parse_vimgrep(out.data, path, sizeof(path), &line, &col)) {
        mag_editor_set_status(ed, true, "invalid grep selection");
        mag_strbuf_free(&out);
        return MAG_ERR_INVALID_ARG;
    }

    st = mag_nav_open_location(ed, path, line, col);
    mag_strbuf_free(&out);
    return st;
}

mag_status mag_nav_switch_buffer(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL) {
        return MAG_ERR_INVALID_ARG;
    }

    mag_strbuf input;
    mag_strbuf_init(&input);
    mag_status st = mag_nav_format_mru_buffers(ed->bufmgr, &input);
    if (st != MAG_OK) {
        mag_strbuf_free(&input);
        return st;
    }

    const char *cmd =
        "fzf --prompt='buffers> ' --header='Enter: switch | Ctrl-D: close' "
        "--layout=reverse --height=100% --border=rounded "
        "--delimiter='\t' --with-nth=2.. --expect=ctrl-d";

    mag_strbuf out;
    mag_strbuf_init(&out);
    int code = -1;
    st = run_tty_picker(ctx, cmd, input.data ? input.data : "", input.len, &out,
                        &code);
    mag_strbuf_free(&input);

    if (st != MAG_OK) {
        mag_strbuf_free(&out);
        mag_editor_set_status(ed, true, "buffer switcher failed");
        return st;
    }

    if (!handle_fzf_exit(ed, code) || out.data == NULL || out.len == 0) {
        mag_strbuf_free(&out);
        return MAG_OK;
    }

    uint64_t buf_id = 0;
    bool should_delete = false;
    if (!mag_nav_parse_buffer_choice(out.data, &buf_id, &should_delete)) {
        mag_strbuf_free(&out);
        return MAG_OK;
    }
    mag_strbuf_free(&out);

    if (should_delete) {
        st = mag_bufmgr_close(ed->bufmgr, buf_id, false);
        if (st == MAG_ERR_DIRTY) {
            mag_editor_set_status(ed, true,
                                  "buffer modified (save or use :bd!)");
            return st;
        }
        if (mag_bufmgr_count(ed->bufmgr) == 0) {
            (void)mag_bufmgr_new_empty(ed->bufmgr, NULL, false);
        }
        mag_editor_set_status(ed, false, "closed buffer %llu",
                              (unsigned long long)buf_id);
        return st;
    }

    st = mag_bufmgr_switch(ed->bufmgr, buf_id);
    if (st == MAG_OK) {
        mag_editor_set_status(ed, false, "%s",
                              mag_buffer_display_name(
                                  mag_editor_current_buf(ed)));
    }
    return st;
}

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

void mag_nav_attach(mag_editor *ed, mag_nav_ctx *ctx) {
    if (ed == NULL) {
        return;
    }
    ed->nav_handler = editor_nav_dispatch;
    ed->nav_ctx = ctx;
}
