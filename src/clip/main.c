/* dwm-clip - dwm-modern RAM clipboard daemon, CLI, screenshot (shot), and pin suite. */
#include "clip/clip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void
usage(void) {
    fprintf(stderr,
            "usage: dwm-clip <command> [args...]\n"
            "  daemon            run RAM clipboard daemon\n"
            "  put [mime]        store stdin into clipboard (default text/plain)\n"
            "  get [id]          write clipboard entry to stdout\n"
            "  list              list clipboard history\n"
            "  select <id>       promote entry as active clipboard\n"
            "  save <id> <path>  save entry bytes to file\n"
            "  clear             clear clipboard history\n"
            "  shot              interactive screenshot with 0-Alpha dim & annotate\n"
            "  pin [id|path]     pin clipboard image or PNG file on screen\n");
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        usage();
        return EXIT_FAILURE;
    }
    if (strcmp(argv[1], "-v") == 0) {
        puts("dwm-clip-0.1.0");
        return EXIT_SUCCESS;
    }
    if (strcmp(argv[1], "daemon") == 0)
        return clip_daemon_run(argc - 1, argv + 1);
    if (strcmp(argv[1], "shot") == 0)
        return clip_shot_run(argc - 1, argv + 1);
    if (strcmp(argv[1], "pin") == 0)
        return clip_pin_run(argc - 1, argv + 1);
    if (strcmp(argv[1], "put") == 0 ||
        strcmp(argv[1], "get") == 0 ||
        strcmp(argv[1], "list") == 0 ||
        strcmp(argv[1], "select") == 0 ||
        strcmp(argv[1], "save") == 0 ||
        strcmp(argv[1], "clear") == 0)
        return clip_cli_run(argc - 1, argv + 1);

    usage();
    return EXIT_FAILURE;
}
