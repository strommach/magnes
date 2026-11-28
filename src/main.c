#include "magnes.h"

#include <stdio.h>
#include <string.h>

static void print_usage(FILE *out) {
    fprintf(out,
            "Usage: mag [options] [file...]\n"
            "\n"
            "Options:\n"
            "  -v, --version    Print version information\n"
            "  -h, --help       Show this help message\n"
            "      --selftest   Verify editcore and LuaJIT runtime linkage\n");
}

static void print_version(void) {
    printf("mag %s (editcore %s, %s)\n", mag_version_string(),
           mag_editcore_version_string(), mag_lua_version_string());
}

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-v") == 0 || strcmp(arg, "--version") == 0) {
            print_version();
            return 0;
        }
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(stdout);
            return 0;
        }
        if (strcmp(arg, "--selftest") == 0) {
            mag_status st = mag_runtime_selftest();
            if (st != MAG_OK) {
                fprintf(stderr, "mag: runtime selftest failed (status=%d)\n",
                        (int)st);
                return 1;
            }
            printf("mag: runtime selftest ok (editcore %s, %s)\n",
                   mag_editcore_version_string(), mag_lua_version_string());
            return 0;
        }
        if (arg[0] == '-') {
            fprintf(stderr, "mag: unknown option '%s'\n", arg);
            print_usage(stderr);
            return 2;
        }
    }

    print_version();
    return 0;
}
