#ifndef FND_CLI_H
#define FND_CLI_H

#include "fnd.h"

/* Returns 0 on success, 1 on error, 2 if help/version was printed. */
int parse_cli(int argc, char **argv, struct options *opt, char **errmsg);
void free_options(struct options *opt);

#endif
