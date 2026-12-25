#include "fnd.h"
#include "cli.h"
#include "traverse.h"
#include "util.h"
#include "plat/fs.h"
#include "plat/signal.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include "plat/win32_util.h"
#endif

static int run_main(int argc, char **argv) {
    struct options opt;
    char *errmsg = NULL;
    fnd_platform_init();
    int rc = parse_cli(argc, argv, &opt, &errmsg);
    if (rc == 2)
        return 0;
    if (rc != 0) {
        fprintf(stderr, "fnd: %s\n", errmsg ? errmsg : "invalid arguments");
        fprintf(stderr, "Try 'fnd --help' for more information.\n");
        fnd_free(errmsg);
        free_options(&opt);
        return 2;
    }
    fnd_set_sigpipe(opt.find_mode);
    int rc_run = traverse_run(&opt);
    free_options(&opt);
    return rc_run;
}

#ifndef _WIN32
int main(int argc, char **argv) {
    return run_main(argc, argv);
}
#else
int wmain(int argc, wchar_t **wargv) {
    char **argv = xcalloc((size_t)argc + 1, sizeof(char *));
    for (int i = 0; i < argc; i++)
        argv[i] = fnd_wide_to_utf8(wargv[i], -1);
    int rc = run_main(argc, argv);
    for (int i = 0; i < argc; i++)
        fnd_free(argv[i]);
    fnd_free(argv);
    return rc;
}
#endif
