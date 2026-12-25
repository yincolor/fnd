#include "uring.h"
#include "util.h"
#include "plat/thread.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#define DEFAULT_URING_DEPTH 64

static unsigned parse_depth(void) {
    const char *env = getenv("FND_URING_DEPTH");
    if (env && *env) {
        char *end = NULL;
        unsigned long v = strtoul(env, &end, 10);
        if (end != env && *end == '\0' && v >= 4 && v <= 4096)
            return (unsigned)v;
    }
    return DEFAULT_URING_DEPTH;
}

void uring_global_init(struct uring_global *g) {
    memset(g, 0, sizeof(*g));
    atomic_init(&g->available, false);
    atomic_init(&g->statx_ok, false);
    atomic_init(&g->disabled, false);
    atomic_init(&g->probe_state, 0);
    g->depth = parse_depth();
    const char *env = getenv("FND_NO_URING");
    if (env && env[0] == '1' && env[1] == '\0')
        atomic_store(&g->disabled, true);
}

/* Probe io_uring only when statx batching is actually first needed. */
static void uring_ensure_probed(struct uring_global *g) {
    if (atomic_load_explicit(&g->disabled, memory_order_relaxed))
        return;
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(
            &g->probe_state, &expected, 1,
            memory_order_acq_rel, memory_order_acquire)) {
        struct io_uring ring;
        int ret = io_uring_queue_init(g->depth, &ring, 0);
        if (ret == 0) {
            atomic_store(&g->available, true);
            struct statx stx;
            struct io_uring_sqe *sqe = io_uring_get_sqe(&ring);
            if (sqe) {
                io_uring_prep_statx(sqe, AT_FDCWD, ".",
                                    AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT,
                                    STATX_BASIC_STATS, &stx);
                io_uring_sqe_set_data(sqe, (void *)(uintptr_t)1);
                int sub;
                do {
                    sub = io_uring_submit(&ring);
                } while (sub == -EINTR);
                if (sub > 0) {
                    struct io_uring_cqe *cqe = NULL;
                    int wr;
                    do {
                        wr = io_uring_wait_cqe(&ring, &cqe);
                    } while (wr == -EINTR);
                    if (wr == 0 && cqe) {
                        if (cqe->res >= 0)
                            atomic_store(&g->statx_ok, true);
                        io_uring_cqe_seen(&ring, cqe);
                    }
                }
            }
            io_uring_queue_exit(&ring);
        }
        atomic_store_explicit(&g->probe_state, 2, memory_order_release);
        return;
    }
    while (atomic_load_explicit(&g->probe_state, memory_order_acquire) != 2)
        fnd_yield();
}

bool uring_worker_init(struct uring_worker *w, struct uring_global *g) {
    if (w->inited)
        return w->usable;
    if (w->init_attempted)
        return false;
    w->init_attempted = true;
    if (atomic_load(&g->disabled))
        return false;
    uring_ensure_probed(g);
    if (!atomic_load(&g->statx_ok))
        return false;
    int ret = io_uring_queue_init(g->depth, &w->ring, 0);
    if (ret < 0)
        return false;
    w->inited = true;
    w->usable = true;
    return true;
}

void uring_worker_exit(struct uring_worker *w) {
    if (w->inited) {
        io_uring_queue_exit(&w->ring);
        w->inited = false;
        w->usable = false;
    }
    fnd_free(w->stx_buf);
    w->stx_buf = NULL;
    w->stx_cap = 0;
}

static void map_kstatx(const struct statx *src, struct fnd_stat *dst) {
    memset(dst, 0, sizeof(*dst));
    dst->stx_mask = (uint32_t)src->stx_mask;
    dst->stx_mode = src->stx_mode;
    dst->stx_nlink = src->stx_nlink;
    dst->stx_uid = src->stx_uid;
    dst->stx_gid = src->stx_gid;
    dst->stx_ino = src->stx_ino;
    dst->stx_size = src->stx_size;
    dst->stx_blocks = src->stx_blocks;
    dst->stx_dev_major = src->stx_dev_major;
    dst->stx_dev_minor = src->stx_dev_minor;
    dst->stx_rdev_major = src->stx_rdev_major;
    dst->stx_rdev_minor = src->stx_rdev_minor;
    dst->stx_atime.tv_sec = src->stx_atime.tv_sec;
    dst->stx_atime.tv_nsec = (uint32_t)src->stx_atime.tv_nsec;
    dst->stx_btime.tv_sec = src->stx_btime.tv_sec;
    dst->stx_btime.tv_nsec = (uint32_t)src->stx_btime.tv_nsec;
    dst->stx_ctime.tv_sec = src->stx_ctime.tv_sec;
    dst->stx_ctime.tv_nsec = (uint32_t)src->stx_ctime.tv_nsec;
    dst->stx_mtime.tv_sec = src->stx_mtime.tv_sec;
    dst->stx_mtime.tv_nsec = (uint32_t)src->stx_mtime.tv_nsec;
}

/* Reap exactly `count` completions, filling errs and detecting unsupported
   statx errors. Returns false only if the CQ ring could not be reaped. */
static bool reap_cqes(struct uring_worker *w, size_t count,
                      int *errs, size_t n, bool *unsupported) {
    for (size_t i = 0; i < count; i++) {
        struct io_uring_cqe *cqe = NULL;
        int ret;
        do {
            ret = io_uring_wait_cqe(&w->ring, &cqe);
        } while (ret == -EINTR);
        if (ret < 0 || !cqe)
            return false;
        uintptr_t tag = (uintptr_t)io_uring_cqe_get_data(cqe);
        int res = cqe->res;
        if (tag > 0) {
            size_t idx = tag - 1;
            if (idx < n) {
                errs[idx] = res < 0 ? -res : 0;
                if (res == -EINVAL || res == -EOPNOTSUPP || res == -ENOSYS ||
                    res == -EPERM)
                    *unsupported = true;
            }
        }
        io_uring_cqe_seen(&w->ring, cqe);
    }
    return true;
}

int uring_batch_statx(struct uring_worker *w, struct uring_global *g,
                      fnd_handle dir, const char **names, size_t n, int flags,
                      struct fnd_stat *out, int *errs,
                      struct worker_stats *stats) {
    if (n == 0)
        return 0;
    if (!fnd_handle_valid(dir))
        return -1;
    int dirfd = (int)dir;
    int known = (int)(FND_STAT_NOFOLLOW | FND_STAT_NO_AUTOMOUNT);
    int kflags = flags & ~known;
    if (flags & FND_STAT_NOFOLLOW)
        kflags |= AT_SYMLINK_NOFOLLOW;
#ifdef AT_NO_AUTOMOUNT
    if (flags & FND_STAT_NO_AUTOMOUNT)
        kflags |= AT_NO_AUTOMOUNT;
#else
    if (flags & FND_STAT_NO_AUTOMOUNT)
        kflags |= 0x800;
#endif
    if (atomic_load(&g->disabled))
        return -1;
    if (!uring_worker_init(w, g)) {
        if (!atomic_load(&g->disabled) && stats)
            stats->uring_fallbacks++;
        return -1;
    }

    size_t start = 0;
    unsigned depth = g->depth;
    if (w->ring.sq.ring_entries > 0 && w->ring.sq.ring_entries < depth)
        depth = w->ring.sq.ring_entries;
    if (depth == 0)
        depth = DEFAULT_URING_DEPTH;

    while (start < n) {
        if (!atomic_load(&g->statx_ok)) {
            uring_worker_exit(w);
            return -1;
        }
        size_t chunk = n - start;
        if (chunk > depth)
            chunk = depth;

        if (w->stx_cap < chunk) {
            struct statx *nb = fnd_realloc(w->stx_buf,
                                       chunk * sizeof(*nb));
            if (!nb) {
                if (stats)
                    stats->uring_fallbacks++;
                return -1;
            }
            w->stx_buf = nb;
            w->stx_cap = chunk;
        }

        size_t queued = 0;
        for (size_t i = 0; i < chunk; i++) {
            struct io_uring_sqe *sqe = io_uring_get_sqe(&w->ring);
            if (!sqe)
                break;
            size_t idx = start + i;
            io_uring_prep_statx(sqe, dirfd, names[idx], kflags,
                                STATX_BASIC_STATS, &w->stx_buf[i]);
            io_uring_sqe_set_data(sqe, (void *)(uintptr_t)(idx + 1));
            queued++;
            if (stats)
                stats->statx_uring_requests++;
        }
        if (queued == 0) {
            if (stats)
                stats->uring_fallbacks++;
            uring_worker_exit(w);
            atomic_store(&g->statx_ok, false);
            return -1;
        }

        size_t submitted = 0;
        bool submit_failed = false;
        while (submitted < queued) {
            int ret = io_uring_submit(&w->ring);
            if (ret < 0) {
                if (ret == -EINTR)
                    continue;
                submit_failed = true;
                break;
            }
            if (ret == 0) {
                submit_failed = true;
                break;
            }
            submitted += (size_t)ret;
        }
        if (submit_failed || submitted < queued) {
            /* Drain whatever the kernel accepted before tearing down the ring
               so no request keeps writing into caller buffers. */
            if (submitted > 0) {
                bool dummy = false;
                (void)reap_cqes(w, submitted, errs, n, &dummy);
            }
            if (stats)
                stats->uring_fallbacks++;
            uring_worker_exit(w);
            atomic_store(&g->statx_ok, false);
            return -1;
        }

        bool unsupported = false;
        if (!reap_cqes(w, queued, errs, n, &unsupported)) {
            if (stats)
                stats->uring_fallbacks++;
            uring_worker_exit(w);
            atomic_store(&g->statx_ok, false);
            return -1;
        }
        if (stats)
            stats->statx_uring_batches++;
        for (size_t i = 0; i < queued; i++) {
            size_t idx = start + i;
            if (errs[idx] == 0)
                map_kstatx(&w->stx_buf[i], &out[idx]);
        }
        if (unsupported) {
            if (stats)
                stats->uring_fallbacks++;
            uring_worker_exit(w);
            atomic_store(&g->statx_ok, false);
            return -1;
        }
        start += queued;
    }
    return 0;
}
