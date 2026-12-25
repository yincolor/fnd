#include "uring.h"
#include <stdlib.h>
#include <string.h>

static unsigned parse_depth(void) {
    const char *env = getenv("FND_URING_DEPTH");
    if (env && *env) {
        char *end = NULL;
        unsigned long v = strtoul(env, &end, 10);
        if (end != env && *end == '\0' && v >= 4 && v <= 4096)
            return (unsigned)v;
    }
    return 64;
}

void uring_global_init(struct uring_global *g) {
    memset(g, 0, sizeof(*g));
    atomic_init(&g->available, false);
    atomic_init(&g->statx_ok, false);
    atomic_init(&g->disabled, true);
    atomic_init(&g->probe_state, 2);
    g->depth = parse_depth();
    const char *env = getenv("FND_NO_URING");
    if (env && env[0] == '1' && env[1] == '\0')
        atomic_store(&g->disabled, true);
}

bool uring_worker_init(struct uring_worker *w, struct uring_global *g) {
    (void)w;
    (void)g;
    return false;
}

void uring_worker_exit(struct uring_worker *w) {
    (void)w;
}

int uring_batch_statx(struct uring_worker *w, struct uring_global *g,
                      fnd_handle dir, const char **names, size_t n, int flags,
                      struct fnd_stat *out, int *errs,
                      struct worker_stats *stats) {
    (void)w;
    (void)g;
    (void)dir;
    (void)names;
    (void)n;
    (void)flags;
    (void)out;
    (void)errs;
    (void)stats;
    return -1;
}
