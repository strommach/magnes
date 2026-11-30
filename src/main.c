#include "editor.h"
#include "lua_api.h"
#include "magnes.h"
#include "nav.h"
#include "pipe.h"
#include "render.h"
#include "syntax.h"
#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(FILE *out) {
    fprintf(out,
            "Usage: mag [options] [file...]\n"
            "\n"
            "Options:\n"
            "  -v, --version      Print version information\n"
            "  -h, --help         Show this help message\n"
            "      --no-config    Skip loading runtime and user init.lua\n"
            "      --selftest     Verify editcore, iridium, rigel, and LuaJIT linkage\n");
}

static void print_version(void) {
    printf("mag %s (editcore %s, rigel %s, %s)\n", mag_version_string(),
           mag_editcore_version_string(), mag_rigel_version_string(),
           mag_lua_version_string());
}

static int run_interactive(int file_count, char **files, bool load_config) {
    mag_term *term = mag_term_create();
    if (term == NULL) {
        fprintf(stderr, "mag: out of memory\n");
        return 1;
    }

    if (mag_term_enter(term) != MAG_OK) {
        fprintf(stderr, "mag: failed to enter raw terminal mode (requires a TTY)\n");
        mag_term_destroy(term);
        return 1;
    }

    size_t width = 80;
    size_t height = 24;
    (void)mag_term_get_size(term, &width, &height);
    size_t view_h = height > 2 ? height - 2 : 1;

    mag_screen *scr = mag_screen_create(width, height);
    mag_editor *ed = mag_editor_create(width, view_h);
    if (scr == NULL || ed == NULL) {
        mag_screen_destroy(scr);
        mag_editor_destroy(ed);
        mag_term_destroy(term);
        fprintf(stderr, "mag: failed to initialize editor\n");
        return 1;
    }

    mag_pipe_attach(ed);

    mag_syntax *syn = mag_syntax_create();
    mag_syntax_attach(ed, syn);

    if (file_count > 0) {
        mag_buffer *initial = mag_editor_current_buf(ed);
        uint64_t initial_id = initial != NULL ? initial->id : 0;
        uint64_t first_opened = 0;

        for (int i = 0; i < file_count; i++) {
            mag_buffer *opened = NULL;
            mag_status st = mag_bufmgr_open(ed->bufmgr, files[i], &opened);
            if (st == MAG_OK && opened != NULL && first_opened == 0) {
                first_opened = opened->id;
            } else if (st != MAG_OK) {
                mag_editor_set_status(ed, true, "cannot open \"%s\"", files[i]);
            }
        }

        if (first_opened != 0) {
            if (initial_id != 0) {
                (void)mag_bufmgr_close(ed->bufmgr, initial_id, true);
            }
            (void)mag_bufmgr_switch(ed->bufmgr, first_opened);
        }
    }

    mag_renderer renderer;
    mag_renderer_init(&renderer);

    mag_nav_ctx nav_ctx;
    memset(&nav_ctx, 0, sizeof(nav_ctx));
    nav_ctx.term = term;
    nav_ctx.renderer = &renderer;
    nav_ctx.screen = scr;
    mag_nav_attach(ed, &nav_ctx);

    mag_lua *lua = mag_lua_create(ed);
    if (lua != NULL && load_config) {
        (void)mag_lua_load_default_configs(lua);
    }

    while (!ed->should_quit) {
        mag_renderer_draw(&renderer, ed, scr);
        (void)mag_term_flush(term, scr);

        int poll_ms = (lua != NULL && mag_lua_active_jobs(lua) > 0) ? 15 : 100;
        mag_key key;
        bool resized = false;
        if (mag_term_poll_key(term, poll_ms, &key, &resized)) {
            mag_editor_handle_key(ed, key);
        }
        if (lua != NULL && mag_lua_active_jobs(lua) > 0) {
            (void)mag_lua_poll_jobs(lua, 0);
        }
        if (resized) {
            (void)mag_term_get_size(term, &width, &height);
            (void)mag_screen_resize(scr, width, height);
            mag_bufmgr_resize_views(ed->bufmgr, width,
                                    height > 2 ? height - 2 : 1);
            mag_renderer_invalidate(&renderer);
        }
    }

    mag_lua_destroy(lua);
    mag_syntax_attach(ed, NULL);
    mag_syntax_destroy(syn);
    mag_editor_destroy(ed);
    mag_screen_destroy(scr);
    mag_term_destroy(term);
    return 0;
}

int main(int argc, char **argv) {
    char **files = NULL;
    int file_count = 0;
    bool load_config = true;

    if (argc > 1) {
        files = (char **)calloc((size_t)argc, sizeof(*files));
        if (files == NULL) {
            fprintf(stderr, "mag: out of memory\n");
            return 1;
        }
    }

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-v") == 0 || strcmp(arg, "--version") == 0) {
            free(files);
            print_version();
            return 0;
        }
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            free(files);
            print_usage(stdout);
            return 0;
        }
        if (strcmp(arg, "--no-config") == 0) {
            load_config = false;
            continue;
        }
        if (strcmp(arg, "--selftest") == 0) {
            free(files);
            mag_status st = mag_runtime_selftest();
            if (st != MAG_OK) {
                fprintf(stderr, "mag: runtime selftest failed (status=%d)\n",
                        (int)st);
                return 1;
            }
            printf("mag: runtime selftest ok (editcore %s, rigel %s, %s)\n",
                   mag_editcore_version_string(), mag_rigel_version_string(),
                   mag_lua_version_string());
            return 0;
        }
        if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "mag: unknown option '%s'\n", arg);
            print_usage(stderr);
            free(files);
            return 2;
        }
        files[file_count++] = argv[i];
    }

    int rc = run_interactive(file_count, files, load_config);
    free(files);
    return rc;
}
