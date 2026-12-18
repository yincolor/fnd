#include "fnd.h"
#include "cli.h"
#include "traverse.h"
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <unistd.h>
#include <sys/stat.h>

int main(int argc, char **argv) {
    struct options opt;
    char *errmsg = NULL;
    int rc = parse_cli(argc, argv, &opt, &errmsg);
    if (rc == 2)
        return 0;
    if (rc != 0) {
        fprintf(stderr, "fnd: %s\n", errmsg ? errmsg : "invalid arguments");
        fprintf(stderr, "Try 'fnd --help' for more information.\n");
        free(errmsg);
        free_options(&opt);
        return 2;
    }
    if (opt.find_mode)
        signal(SIGPIPE, SIG_DFL);
    else
        signal(SIGPIPE, SIG_IGN);
    int rc_run = traverse_run(&opt);
    free_options(&opt);
    return rc_run;
}
