#ifndef MAGNES_PIPE_H
#define MAGNES_PIPE_H

#include "editor.h"
#include "magnes.h"
#include "term.h"

#include <stddef.h>

typedef struct mag_pipe_result {
    int exit_code;
    mag_strbuf stdout_buf;
    mag_strbuf stderr_buf;
} mag_pipe_result;

void mag_pipe_result_init(mag_pipe_result *res);
void mag_pipe_result_free(mag_pipe_result *res);

/* Executes shell_cmd via /bin/sh -c using non-blocking poll() multiplexing
 * across stdin, stdout, and stderr (deadlock-free for arbitrarily large inputs
 * and outputs, and safe when the child closes stdin early). */
mag_status mag_pipe_run(const char *shell_cmd, const char *stdin_data,
                        size_t stdin_len, mag_pipe_result *out_res);

/* Kakoune-style editor operations:
 * - filter (|): pipes each selection (or current line in Normal mode) through
 *   shell_cmd and replaces in place inside one atomic undo transaction. Aborts
 *   and leaves buffer untouched on non-zero exit.
 * - insert (!): runs shell_cmd and inserts stdout at every cursor atomically.
 * - run (<M-|>): pipes primary selection/line to shell_cmd and displays output
 *   in statusline (single-line) or a *shell* scratch buffer (multi-line). */
mag_status mag_pipe_filter_selections(mag_editor *ed, const char *shell_cmd);
mag_status mag_pipe_insert_output(mag_editor *ed, const char *shell_cmd);
mag_status mag_pipe_run_to_scratch(mag_editor *ed, const char *shell_cmd);

/* Executes an arbitrary shell command (for :!<cmd>, :make, :cc ...) and shows
 * stdout+stderr in the statusline or a named scratch buffer (shell/make). */
mag_status mag_pipe_exec_command(mag_editor *ed, const char *shell_cmd,
                                 const char *scratch_name,
                                 bool always_open_scratch);

/* Wires the pipe and shell command engine into ed. */
void mag_pipe_attach(mag_editor *ed);

#endif /* MAGNES_PIPE_H */
