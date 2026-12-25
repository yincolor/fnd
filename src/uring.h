#ifndef FND_URING_H
#define FND_URING_H

#include "fnd.h"
#include "plat/fs.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef FND_ENABLE_IO_URING
#include <liburing.h>
struct uring_worker {
    struct io_uring ring;
    bool inited;
    bool usable;
    bool init_attempted;
    struct statx *stx_buf;
    size_t stx_cap;
};
#else
struct uring_worker {
    int unused;
};
#endif

struct uring_global {
    atomic_bool available;
    atomic_bool statx_ok;
    atomic_bool disabled;
    atomic_int probe_state;
    unsigned depth;
};

void uring_global_init(struct uring_global *g);
bool uring_worker_init(struct uring_worker *w, struct uring_global *g);
void uring_worker_exit(struct uring_worker *w);

/* Returns 0 if all requests were processed (errs filled), -1 => caller must
   run the synchronous fallback for the whole batch. */
int uring_batch_statx(struct uring_worker *w, struct uring_global *g,
                      fnd_handle dir, const char **names, size_t n, int flags,
                      struct fnd_stat *out, int *errs,
                      struct worker_stats *stats);

#endif
