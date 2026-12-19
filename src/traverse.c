#include "traverse.h"
#include "expr.h"
#include "ignore.h"
#include "queue.h"
#include "output.h"
#include "uring.h"
#include "fastscan.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <signal.h>
#include <stdarg.h>
#include <spawn.h>
#include <sys/wait.h>
#include <limits.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <pwd.h>
#include <grp.h>

#define DENT_BUF_SIZE (512 * 1024)
#define DENT_INIT_SIZE (8 * 1024)
#define BATCH_DENTS_MAX 4096
#define MAX_DENTS 32768
#define STEAL_MAX 32
#define STOLEN_MAX 64
#define LOCAL_DQ_CAP 8192
#define FND_PATH_FD_THRESHOLD 3500

struct linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

struct dent_ref {
    const char *name;
    uint64_t name_len;
    int64_t d_off;
    uint64_t ino;
    unsigned char d_type;
};

struct global_queue {
    pthread_mutex_t lock;
    struct work_item **items;
    size_t head, tail, cap;
};

struct id_node {
    atomic_int refcount;
    struct id_node *parent;
    uint64_t dev;
    uint64_t ino;
};

static struct id_node *id_node_ref(struct id_node *n);
static void id_node_unref(struct id_node *n);

struct traverse_ctx;
struct worker {
    struct traverse_ctx *ctx;
    int idx;
    struct ws_deque dq;
    struct work_item *stolen[STOLEN_MAX];
    int nstolen;
    unsigned rr;
    char *dent_buf;
    size_t dent_cap;
    struct dent_ref *dents;
    size_t dents_cap;
    char *fs_buf;
    size_t fs_cap;
    char *disp_buf;
    size_t disp_cap;
    const char **stat_names;
    size_t stat_cap;
    struct statx *batch_stx;
    int *batch_err;
    size_t batch_cap;
    const char **target_names;
    struct statx *target_stx;
    int *target_err;
    size_t target_cap;
    int *target_idx;
    size_t target_idx_cap;
    struct out_buf outbuf;
    struct regex_thread rx;
    struct uring_worker uw;
    struct worker_stats stats;
};

struct delete_item {
    char *path;
    uint32_t depth;
};

struct deferred_eval {
    char *fs_path;
    char *disp_path;
    uint32_t depth;
    int root_idx;
    unsigned kind;
    unsigned char d_type;
    struct statx stx;
    bool st_valid;
    bool st_failed;
};

struct traverse_ctx {
    const struct options *opt;
    int nthreads;
    struct worker *workers;
    pthread_t *threads;
    struct global_queue gq;
    _Atomic size_t outstanding;
    _Atomic bool stop;
    _Atomic bool quit;
    _Atomic int64_t results;
    uint64_t now_sec;
    struct output_state out;
    pthread_mutex_t err_lock;
    pthread_mutex_t file_out_lock;
    struct uring_global ug;
    char **root_disp_paths;
    size_t nroot_paths;
    pthread_mutex_t delete_lock;
    pthread_mutex_t wake_lock;
    pthread_cond_t wake_cond;
    _Atomic uint64_t wake_gen;
    _Atomic int sleepers;
    bool workers_ready;
    bool helpers_started;
    struct delete_item *deletes;
    size_t ndeletes, delete_cap;
    struct deferred_eval *defers;
    size_t ndefers, defer_cap;
    char hostname[256];
    char *cwd_str;
    uint64_t post_errors;
};

struct action_env {
    struct worker *w;
};

static _Atomic int g_signal_stop;

static void fnd_signal_handler(int signo) {
    atomic_store_explicit(&g_signal_stop, signo, memory_order_relaxed);
}

static inline bool stop_requested(const struct traverse_ctx *ctx) {
    return atomic_load_explicit(&ctx->stop, memory_order_relaxed) ||
           atomic_load_explicit(&g_signal_stop, memory_order_relaxed) != 0;
}

static struct work_item *work_item_new(void) {
    struct work_item *it = xcalloc(1, sizeof(*it));
    it->dirfd = -1;
    return it;
}

static void work_item_destroy(struct work_item *it) {
    if (!it)
        return;
    free(it->fs_path);
    free(it->disp_path);
    free(it->batch_dents);
    free(it->batch_names);
    ignore_set_unref(it->ignore);
    id_node_unref(it->chain);
    if (it->dirfd >= 0)
        close(it->dirfd);
    free(it);
}

static void gq_init(struct global_queue *q) {
    memset(q, 0, sizeof(*q));
    pthread_mutex_init(&q->lock, NULL);
    q->cap = 64;
    q->items = xmalloc(q->cap * sizeof(*q->items));
}

static void gq_destroy(struct global_queue *q) {
    pthread_mutex_destroy(&q->lock);
    free(q->items);
    memset(q, 0, sizeof(*q));
}

static void gq_push(struct global_queue *q, struct work_item *it) {
    pthread_mutex_lock(&q->lock);
    size_t count = q->tail - q->head;
    if (count == q->cap) {
        size_t newcap = q->cap * 2;
        struct work_item **arr = xmalloc(newcap * sizeof(*arr));
        for (size_t i = 0; i < count; i++)
            arr[i] = q->items[(q->head + i) % q->cap];
        free(q->items);
        q->items = arr;
        q->cap = newcap;
        q->head = 0;
        q->tail = count;
    }
    q->items[q->tail % q->cap] = it;
    q->tail++;
    pthread_mutex_unlock(&q->lock);
}

static bool gq_pop(struct global_queue *q, struct work_item **out) {
    pthread_mutex_lock(&q->lock);
    if (q->head == q->tail) {
        pthread_mutex_unlock(&q->lock);
        return false;
    }
    *out = q->items[q->head % q->cap];
    q->head++;
    if (q->head == q->tail)
        q->head = q->tail = 0;
    pthread_mutex_unlock(&q->lock);
    return true;
}

static struct id_node *id_node_ref(struct id_node *n) {
    if (n)
        atomic_fetch_add_explicit(&n->refcount, 1, memory_order_relaxed);
    return n;
}

static void id_node_unref(struct id_node *n) {
    while (n) {
        int old = atomic_fetch_sub_explicit(&n->refcount, 1, memory_order_acq_rel);
        if (old > 1)
            break;
        struct id_node *p = n->parent;
        free(n);
        n = p;
    }
}

static bool id_chain_contains(const struct id_node *n, uint64_t dev, uint64_t ino) {
    for (; n; n = n->parent) {
        if (n->dev == dev && n->ino == ino)
            return true;
    }
    return false;
}

static struct id_node *id_node_new(struct id_node *parent, uint64_t dev, uint64_t ino) {
    struct id_node *n = xmalloc(sizeof(*n));
    atomic_init(&n->refcount, 1);
    n->parent = id_node_ref(parent);
    n->dev = dev;
    n->ino = ino;
    return n;
}

static void ctx_spawn_helpers(struct traverse_ctx *ctx);

static void ctx_wake_waiters(struct traverse_ctx *ctx, bool all) {
    if (atomic_load_explicit(&ctx->sleepers, memory_order_seq_cst) <= 0)
        return;
    pthread_mutex_lock(&ctx->wake_lock);
    if (all)
        pthread_cond_broadcast(&ctx->wake_cond);
    else
        pthread_cond_signal(&ctx->wake_cond);
    pthread_mutex_unlock(&ctx->wake_lock);
}

/* Takes ownership of the heap-allocated work item. */
static bool ctx_submit(struct traverse_ctx *ctx, struct worker *w,
                       struct work_item *it) {
    if (stop_requested(ctx)) {
        work_item_destroy(it);
        return false;
    }
    atomic_fetch_add_explicit(&ctx->outstanding, 1, memory_order_acq_rel);
    if (!(w && ws_push(&w->dq, it)))
        gq_push(&ctx->gq, it);
    if (ctx->workers_ready && !ctx->helpers_started && ctx->nthreads > 1) {
        bool start = false;
        pthread_mutex_lock(&ctx->wake_lock);
        if (!ctx->helpers_started) {
            ctx->helpers_started = true;
            start = true;
        }
        pthread_mutex_unlock(&ctx->wake_lock);
        if (start)
            ctx_spawn_helpers(ctx);
    }
    atomic_fetch_add_explicit(&ctx->wake_gen, 1, memory_order_seq_cst);
    ctx_wake_waiters(ctx, false);
    return true;
}

static void ctx_item_done(struct traverse_ctx *ctx) {
    size_t rem = atomic_fetch_sub_explicit(&ctx->outstanding, 1,
                                           memory_order_acq_rel) - 1;
    if (rem == 0 || stop_requested(ctx)) {
        atomic_fetch_add_explicit(&ctx->wake_gen, 1, memory_order_seq_cst);
        ctx_wake_waiters(ctx, true);
    }
}

static bool worker_pop(struct worker *w, struct work_item **out) {
    if (w->nstolen > 0) {
        *out = w->stolen[--w->nstolen];
        return true;
    }
    if (ws_pop(&w->dq, out))
        return true;
    struct traverse_ctx *ctx = w->ctx;
    int n = ctx->nthreads;
    unsigned start = (unsigned)((w->idx + (int)(w->rr++)) % n);
    size_t uns = atomic_load_explicit(&ctx->outstanding, memory_order_relaxed);
    size_t max_steal = STEAL_MAX;
    if (uns < (size_t)n * 8)
        max_steal = 8;
    else if (uns < (size_t)n * 64)
        max_steal = 16;
    for (int off = 0; off < n; off++) {
        int vi = (int)((start + (unsigned)off) % (unsigned)n);
        if (vi == w->idx)
            continue;
        struct worker *v = &ctx->workers[vi];
        struct work_item *tmp[STEAL_MAX];
        size_t got = ws_steal_batch(&v->dq, tmp, max_steal);
        if (got > 0) {
            *out = tmp[0];
            for (size_t i = 1; i < got && w->nstolen < STOLEN_MAX; i++)
                w->stolen[w->nstolen++] = tmp[i];
            return true;
        }
    }
    if (gq_pop(&ctx->gq, out))
        return true;
    return false;
}

static void report_error(struct traverse_ctx *ctx, struct worker *w,
                         const char *path, int err) {
    if (w) {
        w->stats.errors++;
        if (err == ENOENT || err == ENOTDIR)
            w->stats.err_enoent++;
        else if (err == EACCES || err == EPERM)
            w->stats.err_eacces++;
        else if (err == ELOOP)
            w->stats.err_eloop++;
        else
            w->stats.err_other++;
    }
    if (ctx->opt->quiet)
        return;
    pthread_mutex_lock(&ctx->err_lock);
    fprintf(stderr, "fnd: %s: %s\n", path, strerror(err));
    pthread_mutex_unlock(&ctx->err_lock);
}

/* fd mode silently skips directories it cannot access (fd convention);
   find mode reports them and makes the run fail. */
static void report_dir_error(struct traverse_ctx *ctx, struct worker *w,
                             const char *path, int err) {
    if (!ctx->opt->find_mode && (err == EACCES || err == EPERM))
        return;
    report_error(ctx, w, path, err);
}

static char *join_buf_len(char **buf, size_t *cap, const char *dir, size_t dl,
                          const char *name, size_t nl, size_t *out_len) {
    size_t need = dl + nl + 4;
    if (*cap < need) {
        *cap = need * 2;
        *buf = xrealloc(*buf, *cap);
    }
    char *out = *buf;
    size_t pos = 0;
    if (dl == 0) {
        memcpy(out, name, nl);
        pos = nl;
    } else if (dl == 1 && dir[0] == '/') {
        out[pos++] = '/';
        memcpy(out + pos, name, nl);
        pos += nl;
    } else {
        memcpy(out, dir, dl);
        pos = dl;
        out[pos++] = '/';
        memcpy(out + pos, name, nl);
        pos += nl;
    }
    out[pos] = '\0';
    if (out_len)
        *out_len = pos;
    return out;
}

static void fd_exec_handle_path(struct worker *w, const char *path);

static uint32_t out_path_choice(const struct options *opt) {
    return opt->absolute_path ? 1u : 0u;
}

static bool stats_json_requested(void);

static bool measure_timings(const struct traverse_ctx *ctx) {
    return ctx->opt->stats || stats_json_requested();
}

static void defer_dir_eval(struct traverse_ctx *ctx,
                           const char *fs_path, const char *disp_path,
                           uint32_t depth, int root_idx, unsigned kind,
                           unsigned char d_type, const struct statx *stx,
                           bool st_valid, bool st_failed) {
    pthread_mutex_lock(&ctx->delete_lock);
    if (ctx->ndefers == ctx->defer_cap) {
        ctx->defer_cap = ctx->defer_cap ? ctx->defer_cap * 2 : 64;
        ctx->defers = xrealloc(ctx->defers,
                               ctx->defer_cap * sizeof(*ctx->defers));
    }
    struct deferred_eval *d = &ctx->defers[ctx->ndefers++];
    memset(d, 0, sizeof(*d));
    d->fs_path = xstrdup(fs_path);
    d->disp_path = xstrdup(disp_path);
    d->depth = depth;
    d->root_idx = root_idx;
    d->kind = kind;
    d->d_type = d_type;
    d->st_valid = st_valid;
    d->st_failed = st_failed;
    if (stx)
        d->stx = *stx;
    pthread_mutex_unlock(&ctx->delete_lock);
}

static char *fd_format_expand(const char *fmt, const char *path, size_t len,
                              size_t *out_len) {
    struct {
        char *p;
        size_t n, cap;
    } b = {0};
    const char *base = path + len;
    while (base > path && base[-1] != '/')
        base--;
    size_t base_len = (size_t)(path + len - base);
    const char *parent_end = base;
    if (parent_end > path && parent_end[-1] == '/')
        parent_end--;
    size_t parent_len = (size_t)(parent_end - path);
    if (parent_len == 0) {
        base = path; base_len = len; parent_len = (size_t)(path - path);
    }
    size_t stem_len = base_len;
    for (size_t i = base_len; i > 1; i--) {
        if (base[i - 1] == '.') { stem_len = i - 1; break; }
    }
    #define FB_ADD(ptr,cnt) do { \
        size_t _n = (cnt); \
        if (b.n + _n + 1 > b.cap) { \
            while (b.n + _n + 1 > b.cap) b.cap = b.cap ? b.cap * 2 : 128; \
            b.p = xrealloc(b.p, b.cap); \
        } \
        memcpy(b.p + b.n, (ptr), _n); b.n += _n; b.p[b.n] = '\0'; \
    } while (0)
    const char *f = fmt;
    while (*f) {
        if (*f == '{') {
            if (f[1] == '{') { FB_ADD("{", 1); f += 2; continue; }
            if (f[1] == '}') { FB_ADD(path, len); f += 2; continue; }
            if (f[1] == '/' && f[2] == '}') {
                FB_ADD(base, base_len); f += 3; continue;
            }
            if (f[1] == '/' && f[2] == '/' && f[3] == '}') {
                FB_ADD(path, parent_len); f += 4; continue;
            }
            if (f[1] == '/' && f[2] == '.' && f[3] == '}') {
                FB_ADD(base, stem_len); f += 4; continue;
            }
        }
        if (*f == '}' && f[1] == '}') { FB_ADD("}", 1); f += 2; continue; }
        FB_ADD(f, 1); f++;
    }
    #undef FB_ADD
    if (!b.p) b.p = xstrdup("");
    if (out_len) *out_len = b.n;
    return b.p;
}

static void append_out_bytes(struct worker *w, const char *data, size_t len) {
    if (!len)
        return;
    out_emit_raw(&w->outbuf, &w->ctx->out, data, len);
}

static void record_list_details(struct worker *w, const char *path, size_t len,
                                unsigned kind) {
    struct statx stx;
    int flags = w->ctx->opt->follow ? 0
                                    : (AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT);
    char *p = xstrndup(path, len);
    bool ok = statx(AT_FDCWD, p, flags, STATX_BASIC_STATS, &stx) == 0;
    char ms[11];
    const char *rwx = "rwxrwxrwx";
    uint32_t mode = ok ? stx.stx_mode : (kind == KIND_DIR ? S_IFDIR : S_IFREG);
    ms[0] = kind == KIND_DIR ? 'd' : kind == KIND_SYMLINK ? 'l' :
            kind == KIND_PIPE ? 'p' : kind == KIND_SOCKET ? 's' :
            kind == KIND_BLOCK ? 'b' : kind == KIND_CHAR ? 'c' : '-';
    for (int i = 0; i < 9; i++)
        ms[i + 1] = (mode & (1u << (8 - i))) ? rwx[i] : '-';
    ms[10] = '\0';
    if (mode & 04000) ms[3] = (mode & 0100) ? 's' : 'S';
    if (mode & 02000) ms[6] = (mode & 0010) ? 's' : 'S';
    if (mode & 01000) ms[9] = (mode & 0001) ? 't' : 'T';
    char uname[64] = "?", gname[64] = "?";
    if (ok) {
        struct passwd pwbuf, *pwres = NULL;
        struct group grbuf, *grres = NULL;
        char pbuf[4096], gbuf[4096];
        if (getpwuid_r(stx.stx_uid, &pwbuf, pbuf, sizeof(pbuf), &pwres) == 0 &&
            pwres)
            snprintf(uname, sizeof(uname), "%s", pwres->pw_name);
        else
            snprintf(uname, sizeof(uname), "%u", stx.stx_uid);
        if (getgrgid_r(stx.stx_gid, &grbuf, gbuf, sizeof(gbuf), &grres) == 0 &&
            grres)
            snprintf(gname, sizeof(gname), "%s", grres->gr_name);
        else
            snprintf(gname, sizeof(gname), "%u", stx.stx_gid);
    }
    char date[64] = "?";
    if (ok) {
        time_t t = (time_t)stx.stx_mtime.tv_sec;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(date, sizeof(date), "%b %e %H:%M", &tm);
    }
    char line[4096];
    int n;
    if (kind == KIND_SYMLINK) {
        char target[1024];
        ssize_t tl = readlink(p, target, sizeof(target) - 1);
        if (tl >= 0) { target[tl] = '\0'; }
        else target[0] = '\0';
        n = snprintf(line, sizeof(line),
                     "%s %2llu %-8s %-8s %8llu %s %s -> %s\n",
                     ms, ok ? (unsigned long long)stx.stx_nlink : 1ULL,
                     uname, gname, ok ? (unsigned long long)stx.stx_size : 0ULL,
                     date, p, target);
    } else {
        n = snprintf(line, sizeof(line),
                     "%s %2llu %-8s %-8s %8llu %s %s\n",
                     ms, ok ? (unsigned long long)stx.stx_nlink : 1ULL,
                     uname, gname, ok ? (unsigned long long)stx.stx_size : 0ULL,
                     date, p);
    }
    if (n > 0) {
        if ((size_t)n > sizeof(line) - 1)
            n = (int)(sizeof(line) - 1);
        append_out_bytes(w, line, (size_t)n);
    }
    free(p);
}

static void record_hlink(struct worker *w, const char *path, size_t len) {
    struct traverse_ctx *ctx = w->ctx;
    char absbuf[4096];
    const char *abs = path;
    if (len == 0 || path[0] != '/') {
        const char *cwd = ctx->cwd_str ? ctx->cwd_str : "";
        size_t cl = strlen(cwd);
        size_t add = cl && cwd[cl - 1] == '/' ? 0 : 1;
        if (cl + add + len + 1 <= sizeof(absbuf)) {
            memcpy(absbuf, cwd, cl);
            size_t pos = cl;
            if (add) absbuf[pos++] = '/';
            memcpy(absbuf + pos, path, len);
            pos += len;
            absbuf[pos] = '\0';
            abs = absbuf;
        }
    }
    char open[1024];
    int on = snprintf(open, sizeof(open), "\x1b]8;;file://%s%s\x1b\\",
                      ctx->hostname, abs);
    if (on > 0) {
        if ((size_t)on < sizeof(open)) {
            append_out_bytes(w, open, (size_t)on);
        } else {
            /* snprintf truncated: grow to the exact required size so the
               full OSC-8 URL is emitted without reading past `open`. */
            char *big = xmalloc((size_t)on + 1);
            int n2 = snprintf(big, (size_t)on + 1,
                              "\x1b]8;;file://%s%s\x1b\\",
                              ctx->hostname, abs);
            if (n2 > 0)
                append_out_bytes(w, big, (size_t)n2);
            free(big);
        }
    }
    append_out_bytes(w, path, len);
    append_out_bytes(w, "\x1b]8;;\x1b\\", 7);
    char term = ctx->out.print0 ? '\0' : '\n';
    append_out_bytes(w, &term, 1);
}

static void record_result(struct worker *w, const char *path, size_t len,
                          unsigned kind, uint32_t mode) {
    struct traverse_ctx *ctx = w->ctx;
    const struct options *opt = ctx->opt;
    int64_t max = opt->max_results;
    bool emit = true;
    if (max >= 0) {
        int64_t old = atomic_fetch_add_explicit(&ctx->results, 1,
                                                memory_order_relaxed);
        if (old >= max)
            emit = false;
        if (old + 1 >= max)
            atomic_store_explicit(&ctx->stop, true, memory_order_relaxed);
    }
    if (emit) {
        if (!opt->find_mode && !opt->absolute_path) {
            bool strip = false;
            if (opt->strip_cwd_prefix == 1)
                strip = true;
            else if (opt->strip_cwd_prefix == 2)
                strip = false;
            else
                strip = opt->implicit_root && !opt->print0 && !opt->fd_exec;
            if (strip && len >= 2 && path[0] == '.' && path[1] == '/') {
                path += 2;
                len -= 2;
            }
        }
        bool measure = measure_timings(ctx);
        uint64_t t0 = measure ? now_monotonic_ns() : 0;
        if (opt->fd_exec) {
            char *p = xstrndup(path, len);
            fd_exec_handle_path(w, p);
            free(p);
            w->stats.outputs++;
        } else if (opt->format) {
            size_t out_len = 0;
            char *s = fd_format_expand(opt->format, path, len, &out_len);
            append_out_bytes(w, s, out_len);
            char term = opt->print0 ? '\0' : '\n';
            append_out_bytes(w, &term, 1);
            free(s);
            w->stats.outputs++;
        } else if (opt->list_details) {
            record_list_details(w, path, len, kind);
            w->stats.outputs++;
        } else if (opt->hyperlink_mode == 1 ||
                   (opt->hyperlink_mode == 2 && ctx->out.color)) {
            record_hlink(w, path, len);
            w->stats.outputs++;
        } else {
            bool slash = !opt->find_mode && kind == KIND_DIR;
            out_emit_ex(&w->outbuf, &ctx->out, path, len, kind, mode, slash);
            w->stats.outputs++;
            if (w->outbuf.len >= w->outbuf.cap - 4096)
                out_buf_flush(&w->outbuf, &ctx->out);
        }
        if (measure)
            w->stats.ns_output += now_monotonic_ns() - t0;
    }
}

static bool entry_stat_sync(struct worker *w, int dirfd, const char *name,
                            int flags, struct statx *out) {
    w->stats.statx_sync++;
    return statx(dirfd, name, flags, STATX_BASIC_STATS, out) == 0;
}

static void batch_statx_names(struct traverse_ctx *ctx, struct worker *w,
                              int dirfd, const char **names, size_t n,
                              int flags, struct statx *out, int *errs) {
    if (n == 0)
        return;
    int rc = -1;
    bool force_uring = false;
    const char *force_env = getenv("FND_URING_FORCE");
    if (force_env && strcmp(force_env, "1") == 0 && !flags)
        force_uring = false; /* handled below with statfs */
    if (force_env && strcmp(force_env, "1") == 0)
        force_uring = true;
    if (!atomic_load(&ctx->ug.disabled)) {
        bool tmpfs = false;
        if (!force_uring) {
            struct statfs sfs;
            if (fstatfs(dirfd, &sfs) == 0 &&
                (sfs.f_type == TMPFS_MAGIC || sfs.f_type == RAMFS_MAGIC))
                tmpfs = true;
        }
        if (!tmpfs)
            rc = uring_batch_statx(&w->uw, &ctx->ug, dirfd, names, n, flags,
                                   out, errs, &w->stats);
    }
    if (rc != 0) {
        for (size_t i = 0; i < n; i++) {
            if (statx(dirfd, names[i], flags, STATX_BASIC_STATS, &out[i]) == 0)
                errs[i] = 0;
            else
                errs[i] = errno;
            w->stats.statx_sync++;
        }
    }
}


extern char **environ;

static void action_emit_raw(struct eval_ctx *e, const char *data, size_t len) {
    struct action_env *ae = e->action_ctx;
    if (!ae || !ae->w || len == 0)
        return;
    struct worker *w = ae->w;
    struct traverse_ctx *ctx = w->ctx;
    bool measure = measure_timings(ctx);
    uint64_t t0 = measure ? now_monotonic_ns() : 0;
    out_emit_raw(&w->outbuf, &ctx->out, data, len);
    if (measure)
        w->stats.ns_output += now_monotonic_ns() - t0;
}
static void action_emit_file(struct eval_ctx *e, const char *path,
                             const char *data, size_t len) {
    struct action_env *ae = e->action_ctx;
    if (!ae || !ae->w || !path || len == 0)
        return;
    struct worker *w = ae->w;
    struct traverse_ctx *ctx = w->ctx;
    int saved_err = 0;
    /* Serialize each whole write record across workers so concurrent
       -fprint/-fprintf actions to the same path cannot interleave, even if a
       system call performs a partial write. */
    pthread_mutex_lock(&ctx->file_out_lock);
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (fd < 0) {
        saved_err = errno;
    } else {
        const char *p = data;
        size_t left = len;
        while (left > 0) {
            ssize_t wr = write(fd, p, left);
            if (wr < 0) {
                if (errno == EINTR)
                    continue;
                saved_err = errno;
                break;
            }
            p += wr;
            left -= (size_t)wr;
        }
        close(fd);
    }
    pthread_mutex_unlock(&ctx->file_out_lock);
    if (saved_err)
        report_error(ctx, w, path, saved_err);
}

static void action_quit(struct eval_ctx *e) {
    struct action_env *ae = e->action_ctx;
    if (!ae || !ae->w)
        return;
    struct traverse_ctx *ctx = ae->w->ctx;
    atomic_store_explicit(&ctx->quit, true, memory_order_relaxed);
    atomic_store_explicit(&ctx->stop, true, memory_order_relaxed);
}

static void schedule_dir_delete(struct traverse_ctx *ctx, const char *path,
                                uint32_t depth) {
    pthread_mutex_lock(&ctx->delete_lock);
    if (ctx->ndeletes == ctx->delete_cap) {
        ctx->delete_cap = ctx->delete_cap ? ctx->delete_cap * 2 : 16;
        ctx->deletes = xrealloc(ctx->deletes,
                                ctx->delete_cap * sizeof(*ctx->deletes));
    }
    ctx->deletes[ctx->ndeletes].path = xstrdup(path);
    ctx->deletes[ctx->ndeletes].depth = depth;
    ctx->ndeletes++;
    pthread_mutex_unlock(&ctx->delete_lock);
}

static int action_delete(struct eval_ctx *e) {
    struct action_env *ae = e->action_ctx;
    if (!ae || !ae->w)
        return -1;
    struct worker *w = ae->w;
    struct traverse_ctx *ctx = w->ctx;
    if (e->kind == KIND_DIR) {
        if (e->depth == 0 &&
            (strcmp(e->path, ".") == 0 || strcmp(e->path, "/") == 0))
            return 0;
        schedule_dir_delete(ctx, e->fs_path, e->depth);
        return 0;
    }
    int rc;
    if (!e->use_path_stat && e->dirfd >= 0 && e->stat_name)
        rc = unlinkat(e->dirfd, e->stat_name, 0);
    else
        rc = unlink(e->fs_path);
    if (rc < 0) {
        int err = errno;
        if (err == EISDIR || err == EPERM) {
            if (e->depth == 0 &&
                (strcmp(e->path, ".") == 0 || strcmp(e->path, "/") == 0))
                return 0;
            schedule_dir_delete(ctx, e->fs_path, e->depth);
            return 0;
        }
        report_error(ctx, w, e->path, err);
        return -1;
    }
    return 0;
}

struct argv_vec {
    char **v;
    size_t n, cap;
};

static void av_push(struct argv_vec *av, char *s) {
    if (av->n + 2 > av->cap) {
        av->cap = av->cap ? av->cap * 2 : 16;
        av->v = xrealloc(av->v, av->cap * sizeof(char *));
    }
    av->v[av->n++] = s;
    av->v[av->n] = NULL;
}

static char *replace_placeholder(const char *tok, const char *path) {
    size_t tl = strlen(tok), pl = strlen(path);
    size_t count = 0;
    for (const char *p = tok; (p = strstr(p, "{}")) != NULL; p += 2)
        count++;
    size_t need = tl + count * (pl - 2) + 1;
    char *out = xmalloc(need);
    size_t pos = 0;
    for (const char *p = tok; *p; ) {
        if (p[0] == '{' && p[1] == '}') {
            memcpy(out + pos, path, pl);
            pos += pl;
            p += 2;
        } else {
            out[pos++] = *p++;
        }
    }
    out[pos] = '\0';
    return out;
}

static char **build_exec_argv(const struct exec_spec *spec,
                              char **paths, size_t npaths, size_t *out_argc) {
    struct argv_vec av = {0};
    if (spec->has_placeholder) {
        for (size_t i = 0; i < spec->argc; i++) {
            const char *tok = spec->argv[i];
            if (strstr(tok, "{}")) {
                if (npaths > 1 && strcmp(tok, "{}") == 0) {
                    for (size_t k = 0; k < npaths; k++)
                        av_push(&av, xstrdup(paths[k]));
                } else {
                    for (size_t k = 0; k < npaths; k++)
                        av_push(&av, replace_placeholder(tok, paths[k]));
                }
            } else {
                av_push(&av, xstrdup(tok));
            }
        }
    } else {
        for (size_t i = 0; i < spec->argc; i++)
            av_push(&av, xstrdup(spec->argv[i]));
        if (spec->append_if_missing) {
            for (size_t k = 0; k < npaths; k++)
                av_push(&av, xstrdup(paths[k]));
        }
    }
    if (out_argc)
        *out_argc = av.n;
    if (!av.v) {
        av.v = xcalloc(1, sizeof(char *));
        av.cap = 1;
    }
    return av.v;
}

static void free_exec_argv(char **argv) {
    if (!argv)
        return;
    for (size_t i = 0; argv[i]; i++)
        free(argv[i]);
    free(argv);
}

static int spawn_command(char **argv, const char *chdir_path,
                         struct action_env *ae) {
    if (!argv || !argv[0])
        return 127;
    if (ae && ae->w)
        out_buf_flush(&ae->w->outbuf, &ae->w->ctx->out);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (chdir_path && *chdir_path)
        posix_spawn_file_actions_addchdir_np(&fa, chdir_path);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        if (ae && ae->w)
            report_error(ae->w->ctx, ae->w, argv[0], rc);
        return 127;
    }
    int status = 0;
    for (;;) {
        pid_t wr = waitpid(pid, &status, 0);
        if (wr == pid)
            break;
        if (wr < 0 && errno == EINTR) {
            if (atomic_load_explicit(&g_signal_stop, memory_order_relaxed) != 0)
                kill(pid, SIGTERM);
            continue;
        }
        return 127;
    }
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return 1;
}

static void exec_spec_add_pending(struct exec_spec *spec, const char *path,
                                  const char *chdir_path) {
    pthread_mutex_lock(&spec->lock);
    if (spec->npending == spec->pending_cap) {
        spec->pending_cap = spec->pending_cap ? spec->pending_cap * 2 : 16;
        spec->pending = xrealloc(spec->pending,
                                 spec->pending_cap * sizeof(char *));
        spec->pending_dirs = xrealloc(spec->pending_dirs,
                                      spec->pending_cap * sizeof(char *));
    }
    spec->pending[spec->npending] = xstrdup(path);
    spec->pending_dirs[spec->npending] = chdir_path ? xstrdup(chdir_path) : NULL;
    spec->npending++;
    pthread_mutex_unlock(&spec->lock);
}

static void exec_derive_execdir(const struct eval_ctx *e, char **chdir_out,
                                char **arg_out) {
    size_t fl = e->fs_path_len;
    size_t nl = e->name_len;
    if (fl > nl && e->fs_path[fl - nl - 1] == '/') {
        size_t dl = fl - nl - 1;
        if (dl == 0)
            *chdir_out = xstrdup("/");
        else
            *chdir_out = xstrndup(e->fs_path, dl);
    } else {
        *chdir_out = xstrdup(".");
    }
    size_t al = nl + 3;
    char *arg = xmalloc(al);
    snprintf(arg, al, "./%s", e->name);
    *arg_out = arg;
}

static int action_run_exec(struct eval_ctx *e, struct exec_spec *spec) {
    struct action_env *ae = e->action_ctx;
    char *chdir_path = NULL;
    char *path_arg = NULL;
    if (spec->execdir) {
        exec_derive_execdir(e, &chdir_path, &path_arg);
    } else {
        path_arg = xstrdup(e->path);
    }
    if (spec->batch) {
        exec_spec_add_pending(spec, path_arg, spec->execdir ? chdir_path : NULL);
        free(path_arg);
        free(chdir_path);
        return 0;
    }
    char *paths[1] = { path_arg };
    size_t argc = 0;
    char **argv = build_exec_argv(spec, paths, 1, &argc);
    (void)argc;
    int rc = spawn_command(argv, chdir_path, ae);
    free_exec_argv(argv);
    free(path_arg);
    free(chdir_path);
    return rc;
}

struct pending_ent {
    char *path;
    char *chdir;
};

static int pending_ent_cmp(const void *a, const void *b) {
    const struct pending_ent *pa = a, *pb = b;
    const char *da = pa->chdir ? pa->chdir : "";
    const char *db = pb->chdir ? pb->chdir : "";
    return strcmp(da, db);
}

struct spawn_job {
    char **argv;
    char *chdir;
};

struct job_list {
    struct spawn_job *v;
    size_t n, cap;
};

static void jobs_push(struct job_list *jl, char **argv, const char *chdir) {
    if (jl->n == jl->cap) {
        jl->cap = jl->cap ? jl->cap * 2 : 8;
        jl->v = xrealloc(jl->v, jl->cap * sizeof(*jl->v));
    }
    jl->v[jl->n].argv = argv;
    jl->v[jl->n].chdir = chdir ? xstrdup(chdir) : NULL;
    jl->n++;
}

struct parallel_spawn_ctx {
    struct spawn_job *jobs;
    size_t njobs;
    _Atomic size_t next;
};

static void *parallel_spawn_worker(void *arg) {
    struct parallel_spawn_ctx *pc = arg;
    for (;;) {
        size_t i = atomic_fetch_add_explicit(&pc->next, 1,
                                             memory_order_relaxed);
        if (i >= pc->njobs)
            break;
        (void)spawn_command(pc->jobs[i].argv, pc->jobs[i].chdir, NULL);
    }
    return NULL;
}

static void run_spawn_jobs(struct job_list *jl, bool parallel, int concurrency,
                           struct action_env *ae) {
    if (jl->n == 0) {
        free(jl->v);
        return;
    }
    if (!parallel || concurrency <= 1 || jl->n <= 1) {
        for (size_t i = 0; i < jl->n; i++)
            (void)spawn_command(jl->v[i].argv, jl->v[i].chdir, ae);
    } else {
        if (ae && ae->w)
            out_buf_flush(&ae->w->outbuf, &ae->w->ctx->out);
        int nt = concurrency;
        if ((size_t)nt > jl->n)
            nt = (int)jl->n;
        if (nt < 1)
            nt = 1;
        struct parallel_spawn_ctx pc;
        pc.jobs = jl->v;
        pc.njobs = jl->n;
        atomic_init(&pc.next, 0);
        pthread_t *tids = xcalloc((size_t)nt, sizeof(*tids));
        int started = 0;
        for (int i = 0; i < nt; i++) {
            if (pthread_create(&tids[started], NULL, parallel_spawn_worker,
                               &pc) == 0)
                started++;
        }
        for (int i = 0; i < started; i++)
            pthread_join(tids[i], NULL);
        if (started == 0) {
            for (size_t i = 0; i < jl->n; i++)
                (void)spawn_command(jl->v[i].argv, jl->v[i].chdir, ae);
        }
        free(tids);
    }
    for (size_t i = 0; i < jl->n; i++) {
        free_exec_argv(jl->v[i].argv);
        free(jl->v[i].chdir);
    }
    free(jl->v);
}

static void flush_exec_spec(struct action_env *ae, struct exec_spec *spec,
                            uint32_t batch_size, bool parallel,
                            int concurrency) {
    if (!spec || !spec->batch)
        return;
    pthread_mutex_lock(&spec->lock);
    size_t n = spec->npending;
    char **paths = spec->pending;
    char **dirs = spec->pending_dirs;
    spec->pending = NULL;
    spec->pending_dirs = NULL;
    spec->npending = spec->pending_cap = 0;
    pthread_mutex_unlock(&spec->lock);
    if (n == 0) {
        free(paths);
        free(dirs);
        return;
    }
    struct job_list jl = {0};
    if (spec->execdir) {
        struct pending_ent *ents = xmalloc(n * sizeof(*ents));
        for (size_t i = 0; i < n; i++) {
            ents[i].path = paths[i];
            ents[i].chdir = dirs ? dirs[i] : NULL;
        }
        qsort(ents, n, sizeof(*ents), pending_ent_cmp);
        size_t max = batch_size ? batch_size : n;
        size_t i = 0;
        while (i < n) {
            size_t j = i + 1;
            while (j < n) {
                const char *a = ents[i].chdir ? ents[i].chdir : "";
                const char *b = ents[j].chdir ? ents[j].chdir : "";
                if (strcmp(a, b) != 0)
                    break;
                j++;
            }
            const char *cdir = ents[i].chdir;
            for (size_t start = i; start < j; start += max) {
                size_t count = j - start;
                if (count > max)
                    count = max;
                char **sub = xmalloc(count * sizeof(char *));
                for (size_t k = 0; k < count; k++)
                    sub[k] = ents[start + k].path;
                size_t argc = 0;
                char **argv = build_exec_argv(spec, sub, count, &argc);
                (void)argc;
                if (!(ae && ae->w && stop_requested(ae->w->ctx)))
                    jobs_push(&jl, argv, cdir);
                else
                    free_exec_argv(argv);
                free(sub);
            }
            i = j;
        }
        for (size_t k = 0; k < n; k++) {
            free(ents[k].path);
            free(ents[k].chdir);
        }
        free(ents);
        free(paths);
        free(dirs);
    } else {
        size_t max = batch_size ? batch_size : n;
        for (size_t start = 0; start < n; start += max) {
            size_t count = n - start;
            if (count > max)
                count = max;
            size_t argc = 0;
            char **argv = build_exec_argv(spec, paths + start, count, &argc);
            (void)argc;
            jobs_push(&jl, argv, NULL);
        }
        for (size_t i = 0; i < n; i++)
            free(paths[i]);
        free(paths);
        if (dirs) {
            for (size_t i = 0; i < n; i++)
                free(dirs[i]);
            free(dirs);
        }
    }
    run_spawn_jobs(&jl, parallel, concurrency, ae);
}

static void flush_expr_execs(const struct expr *e, struct action_env *ae,
                             uint32_t batch_size, bool parallel,
                             int concurrency) {
    if (!e)
        return;
    if (e->type == EXPR_PRED) {
        if (e->pred->kind == PRED_EXEC)
            flush_exec_spec(ae, e->pred->u.exec, batch_size, parallel,
                            concurrency);
        return;
    }
    for (size_t i = 0; i < e->nkids; i++)
        flush_expr_execs(e->kids[i], ae, batch_size, parallel, concurrency);
}

static void fd_exec_handle_path(struct worker *w, const char *path) {
    struct options *opt = (struct options *)w->ctx->opt;
    struct exec_spec *spec = opt->fd_exec;
    if (!spec)
        return;
    struct action_env ae = { w };
    if (spec->batch) {
        exec_spec_add_pending(spec, path, NULL);
        return;
    }
    char *paths[1] = { (char *)path };
    size_t argc = 0;
    char **argv = build_exec_argv(spec, paths, 1, &argc);
    (void)argc;
    (void)spawn_command(argv, NULL, &ae);
    free_exec_argv(argv);
}

static int delete_item_cmp(const void *a, const void *b) {
    const struct delete_item *da = a, *db = b;
    if (da->depth != db->depth)
        return da->depth > db->depth ? -1 : 1;
    size_t la = strlen(da->path), lb = strlen(db->path);
    if (la != lb)
        return la > lb ? -1 : 1;
    return strcmp(da->path, db->path);
}

static void flush_deferred_deletes(struct traverse_ctx *ctx) {
    if (ctx->ndeletes == 0)
        return;
    qsort(ctx->deletes, ctx->ndeletes, sizeof(*ctx->deletes), delete_item_cmp);
    for (size_t i = 0; i < ctx->ndeletes; i++) {
        if (rmdir(ctx->deletes[i].path) < 0) {
            int err = errno;
            ctx->post_errors++;
            if (!ctx->opt->quiet) {
                pthread_mutex_lock(&ctx->err_lock);
                fprintf(stderr, "fnd: %s: %s\n", ctx->deletes[i].path,
                        strerror(err));
                pthread_mutex_unlock(&ctx->err_lock);
            }
        }
        free(ctx->deletes[i].path);
    }
    free(ctx->deletes);
    ctx->deletes = NULL;
    ctx->ndeletes = ctx->delete_cap = 0;
}

static bool entry_is_dir_kind(unsigned kind) {
    return kind == KIND_DIR;
}

static int deferred_eval_cmp(const void *a, const void *b) {
    const struct deferred_eval *da = a, *db = b;
    if (da->depth != db->depth)
        return da->depth > db->depth ? -1 : 1;
    size_t la = strlen(da->disp_path), lb = strlen(db->disp_path);
    if (la != lb)
        return la > lb ? -1 : 1;
    return strcmp(da->disp_path, db->disp_path);
}

static void flush_deferred_evals(struct traverse_ctx *ctx) {
    if (ctx->ndefers == 0)
        return;
    struct options *opt = (struct options *)ctx->opt;
    struct worker *w = &ctx->workers[0];
    qsort(ctx->defers, ctx->ndefers, sizeof(*ctx->defers),
          deferred_eval_cmp);
    for (size_t i = 0; i < ctx->ndefers; i++) {
        struct deferred_eval *d = &ctx->defers[i];
        if (stop_requested(ctx)) {
            free(d->fs_path);
            free(d->disp_path);
            continue;
        }
        const char *name = path_basename(d->disp_path);
        struct action_env aenv = { w };
        const char *root_disp = ".";
        if (ctx->root_disp_paths && d->root_idx >= 0 &&
            (size_t)d->root_idx < ctx->nroot_paths)
            root_disp = ctx->root_disp_paths[d->root_idx];
        struct eval_ctx e = {0};
        e.opt = opt;
        e.name = name;
        e.name_len = strlen(name);
        e.path = d->disp_path;
        e.path_len = strlen(d->disp_path);
        e.fs_path = d->fs_path;
        e.fs_path_len = strlen(d->fs_path);
        e.depth = d->depth;
        e.kind = d->kind;
        e.d_type = d->d_type;
        e.dirfd = -1;
        e.stat_name = NULL;
        e.use_path_stat = true;
        e.follow = opt->follow;
        e.stat_flags = (opt->follow || opt->follow_cmdline)
                           ? 0 : (AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT);
        if (d->st_valid) {
            e.stx_buf = d->stx;
            e.stx = &e.stx_buf;
            e.st_valid = true;
        }
        e.st_failed = d->st_failed;
        e.rx = &w->rx;
        e.now_sec = ctx->now_sec;
        e.stats = &w->stats;
        e.emit_raw = action_emit_raw;
        e.emit_file = action_emit_file;
        e.action_ctx = &aenv;
        e.delete_entry = action_delete;
        e.run_exec = action_run_exec;
        e.request_quit = action_quit;
        e.root_disp = root_disp;
        e.root_disp_len = strlen(root_disp);
        bool measure = measure_timings(ctx);
        uint64_t t0 = measure ? now_monotonic_ns() : 0;
        bool matched = expr_eval(opt->expr, &e);
        if (measure)
            w->stats.ns_match += now_monotonic_ns() - t0;
        if (matched && (!opt->find_mode || !opt->find_has_action)) {
            const char *outp = opt->absolute_path ? d->fs_path : d->disp_path;
            size_t out_len = opt->absolute_path ? strlen(d->fs_path)
                                                : strlen(d->disp_path);
            uint32_t mode = e.st_valid ? e.stx->stx_mode : 0;
            record_result(w, outp, out_len, d->kind, mode);
        }
        free(d->fs_path);
        free(d->disp_path);
    }
    free(ctx->defers);
    ctx->defers = NULL;
    ctx->ndefers = ctx->defer_cap = 0;
    out_buf_flush(&w->outbuf, &ctx->out);
}

/* Process a single root entry (used for find root precheck non-directories). */

/* Process a single root entry (used for find root precheck non-directories). */

static bool process_root_entry(struct worker *w, struct work_item *it,
                               const struct statx *stx, unsigned kind) {
    struct traverse_ctx *ctx = w->ctx;
    const struct options *opt = ctx->opt;
    if (it->depth < opt->min_depth || it->depth > opt->max_depth)
        return false;
    const char *disp = it->disp_path && *it->disp_path ? it->disp_path : it->fs_path;
    if (opt->find_mode && opt->depth_first && kind == KIND_DIR) {
        defer_dir_eval(ctx, it->fs_path, disp, it->depth, it->root_idx, kind,
                       0, stx, true, false);
        return false;
    }
    const char *name = path_basename(disp);
    struct action_env aenv = { w };
    const char *root_disp = ".";
    if (ctx->root_disp_paths && it->root_idx >= 0 &&
        (size_t)it->root_idx < ctx->nroot_paths)
        root_disp = ctx->root_disp_paths[it->root_idx];
    struct eval_ctx e = {0};
    e.opt = opt;
    e.name = name;
    e.name_len = strlen(name);
    e.path = disp;
    e.path_len = strlen(disp);
    e.fs_path = it->fs_path;
    e.fs_path_len = strlen(it->fs_path);
    e.depth = 0;
    e.kind = kind;
    e.d_type = 0;
    e.dirfd = -1;
    e.use_path_stat = true;
    e.stat_flags = (opt->follow || opt->follow_cmdline)
                       ? 0 : (AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT);
    e.stx_buf = *stx;
    e.stx = &e.stx_buf;
    e.st_valid = true;
    e.rx = &w->rx;
    e.now_sec = ctx->now_sec;
    e.stats = &w->stats;
    e.emit_raw = action_emit_raw;
    e.emit_file = action_emit_file;
    e.action_ctx = &aenv;
    e.delete_entry = action_delete;
    e.run_exec = action_run_exec;
    e.request_quit = action_quit;
    e.root_disp = root_disp;
    e.root_disp_len = strlen(root_disp);
    bool measure = measure_timings(ctx);
    uint64_t t0 = measure ? now_monotonic_ns() : 0;
    bool matched = expr_eval(opt->expr, &e);
    if (measure)
        w->stats.ns_match += now_monotonic_ns() - t0;
    if (matched && (!opt->find_mode || !opt->find_has_action)) {
        const char *outp = opt->absolute_path ? it->fs_path : disp;
        record_result(w, outp, strlen(outp), kind, e.stx->stx_mode);
    }
    return e.prune_requested;
}

static int root_stat_flags(const struct options *opt) {
    if (opt->follow || opt->follow_cmdline)
        return 0;
    return AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT;
}

static void process_dens(struct worker *w, struct work_item *it, int dirfd,
                          struct dent_ref *dents, size_t effective,
                          struct ignore_set *cur_set, bool git_for_children,
                          struct id_node *cur_chain) {
    struct traverse_ctx *ctx = w->ctx;
    const struct options *opt = ctx->opt;
    if (effective == 0)
        return;
    int stat_flags = opt->follow ? 0 : (AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT);
    bool want_stat = opt->expr_needs_stat || ctx->out.color;
    bool want_size_target = !opt->follow && opt->expr &&
                            expr_needs_symlink_target(opt->expr);
    size_t base_fs_len = strlen(it->fs_path);
    size_t base_disp_len = strlen(it->disp_path);
    bool measure = measure_timings(ctx);

    uint64_t t_stat0 = measure ? now_monotonic_ns() : 0;
    if (want_stat) {
        if (w->batch_cap < effective) {
            w->batch_cap = effective;
            w->batch_stx = xrealloc(w->batch_stx,
                                    w->batch_cap * sizeof(*w->batch_stx));
            w->batch_err = xrealloc(w->batch_err,
                                    w->batch_cap * sizeof(*w->batch_err));
        }
        if (w->stat_cap < effective) {
            w->stat_cap = effective;
            w->stat_names = xrealloc(w->stat_names,
                                     w->stat_cap * sizeof(*w->stat_names));
        }
        for (size_t i = 0; i < effective; i++)
            w->stat_names[i] = dents[i].name;
        batch_statx_names(ctx, w, dirfd, w->stat_names, effective,
                          stat_flags, w->batch_stx, w->batch_err);
    }

    bool has_target_batch = false;
    if (want_size_target) {
        size_t nsym = 0;
        for (size_t i = 0; i < effective; i++) {
            if (dents[i].d_type == DT_LNK)
                nsym++;
        }
        if (nsym > 0) {
            if (w->target_cap < nsym) {
                w->target_cap = nsym;
                w->target_names = xrealloc(w->target_names,
                                           w->target_cap * sizeof(*w->target_names));
                w->target_stx = xrealloc(w->target_stx,
                                         w->target_cap * sizeof(*w->target_stx));
                w->target_err = xrealloc(w->target_err,
                                         w->target_cap * sizeof(*w->target_err));
            }
            if (w->target_idx_cap < effective) {
                w->target_idx_cap = effective;
                w->target_idx = xrealloc(w->target_idx,
                                         w->target_idx_cap * sizeof(*w->target_idx));
            }
            size_t m = 0;
            for (size_t i = 0; i < effective; i++) {
                w->target_idx[i] = -1;
                if (dents[i].d_type == DT_LNK) {
                    w->target_idx[i] = (int)m;
                    w->target_names[m] = dents[i].name;
                    m++;
                }
            }
            batch_statx_names(ctx, w, dirfd, w->target_names, m, 0,
                              w->target_stx, w->target_err);
            has_target_batch = true;
        }
    }
    if (measure)
        w->stats.ns_stat += now_monotonic_ns() - t_stat0;

    for (size_t i = 0; i < effective; i++) {
        if ((i & 0x3F) == 0 && stop_requested(ctx))
            break;
        struct dent_ref *ref = &dents[i];
        const char *name = ref->name;
        size_t name_len = ref->name_len;

        size_t fs_len = 0, disp_len = 0;
        char *fs_entry = join_buf_len(&w->fs_buf, &w->fs_cap, it->fs_path,
                                      base_fs_len, name, name_len, &fs_len);
        char *disp_entry = join_buf_len(&w->disp_buf, &w->disp_cap,
                                        it->disp_path, base_disp_len,
                                        name, name_len, &disp_len);
        uint32_t depth = it->depth + 1;
        w->stats.entries_scanned++;

        struct statx local_stx;
        struct statx *estx = NULL;
        bool est_valid = false, est_failed = false;
        if (want_stat) {
            estx = &w->batch_stx[i];
            if (w->batch_err[i] == 0)
                est_valid = true;
            else
                est_failed = true;
        }

        unsigned kind = kind_from_dtype(ref->d_type);
        if (opt->follow && ref->d_type == DT_LNK) {
            if (!est_valid && !est_failed) {
                if (entry_stat_sync(w, dirfd, name, 0, &local_stx)) {
                    estx = &local_stx;
                    est_valid = true;
                } else {
                    est_failed = true;
                }
            }
            if (est_valid)
                kind = kind_from_mode(estx->stx_mode);
            else
                kind = KIND_SYMLINK;
        } else if (kind == KIND_UNKNOWN) {
            if (!est_valid && !est_failed) {
                if (entry_stat_sync(w, dirfd, name, stat_flags, &local_stx)) {
                    estx = &local_stx;
                    est_valid = true;
                } else {
                    est_failed = true;
                }
            }
            if (est_valid)
                kind = kind_from_mode(estx->stx_mode);
        }

        bool is_dir = (kind == KIND_DIR);

        if (opt->follow && ref->d_type == DT_LNK && is_dir && est_valid && estx) {
            uint64_t tdev = (uint64_t)makedev(estx->stx_dev_major,
                                              estx->stx_dev_minor);
            if (id_chain_contains(cur_chain, tdev, estx->stx_ino)) {
                if (opt->find_mode)
                    report_error(ctx, w, disp_entry, ELOOP);
                w->stats.pruned_entries++;
                continue;
            }
        }

        if (!opt->show_hidden && name[0] == '.' &&
            !(name[0] == '.' && name[1] == '\0') &&
            !(name[0] == '.' && name[1] == '.' && name[2] == '\0')) {
            if (is_dir)
                w->stats.pruned_dirs++;
            else
                w->stats.pruned_entries++;
            continue;
        }

        if (opt->ignore_enabled && cur_set &&
            ignore_is_ignored(cur_set, fs_entry, name, is_dir)) {
            if (is_dir)
                w->stats.pruned_dirs++;
            else
                w->stats.pruned_entries++;
            continue;
        }

        if (opt->excludes && opt->excludes->n > 0 &&
            exclude_list_match(opt->excludes, disp_entry, name)) {
            if (is_dir)
                w->stats.pruned_dirs++;
            else
                w->stats.pruned_entries++;
            continue;
        }

        bool matched = false;
        bool skip_descend = false;
        if (depth >= opt->min_depth && depth <= opt->max_depth) {
            if (opt->find_mode && opt->depth_first && is_dir) {
                defer_dir_eval(ctx, fs_entry, disp_entry, depth, it->root_idx,
                               kind, ref->d_type, estx, est_valid, est_failed);
                matched = false;
            } else {
            struct action_env aenv = { w };
            const char *root_disp = ".";
            if (ctx->root_disp_paths && it->root_idx >= 0 &&
                (size_t)it->root_idx < ctx->nroot_paths)
                root_disp = ctx->root_disp_paths[it->root_idx];
            struct eval_ctx e = {0};
            e.opt = opt;
            e.name = name;
            e.name_len = name_len;
            e.path = disp_entry;
            e.path_len = disp_len;
            e.fs_path = fs_entry;
            e.fs_path_len = fs_len;
            e.depth = depth;
            e.kind = kind;
            e.d_type = ref->d_type;
            e.dirfd = dirfd;
            e.stat_name = name;
            e.use_path_stat = false;
            e.follow = opt->follow;
            e.stat_flags = stat_flags;
            e.stx = estx;
            e.st_valid = est_valid;
            e.st_failed = est_failed;
            int ti = has_target_batch ? w->target_idx[i] : -1;
            if (ti >= 0) {
                if (w->target_err[ti] == 0) {
                    e.target_stx = &w->target_stx[ti];
                    e.target_valid = true;
                } else {
                    e.target_failed = true;
                }
            }
            e.rx = &w->rx;
            e.now_sec = ctx->now_sec;
            e.stats = &w->stats;
            e.emit_raw = action_emit_raw;
    e.emit_file = action_emit_file;
            e.action_ctx = &aenv;
            e.delete_entry = action_delete;
            e.run_exec = action_run_exec;
            e.request_quit = action_quit;
            e.root_disp = root_disp;
            e.root_disp_len = strlen(root_disp);
            uint64_t t_match0 = measure ? now_monotonic_ns() : 0;
            matched = expr_eval(opt->expr, &e);
            if (measure)
                w->stats.ns_match += now_monotonic_ns() - t_match0;
            skip_descend = e.prune_requested ||
                           (opt->prune_matches && matched);
            if (matched && (!opt->find_mode || !opt->find_has_action)) {
                const char *outp = out_path_choice(opt) ? fs_entry : disp_entry;
                size_t out_len = out_path_choice(opt) ? fs_len : disp_len;
                uint32_t mode = (e.st_valid && e.stx) ? e.stx->stx_mode : 0;
                record_result(w, outp, out_len, kind, mode);
            }
            }
        }

        if (is_dir && depth < opt->max_depth && !skip_descend &&
            !stop_requested(ctx)) {
            int pre_fd = -1;
            bool ok = true;
            if (fs_len >= FND_PATH_FD_THRESHOLD) {
                int cflags = O_RDONLY | O_DIRECTORY | O_CLOEXEC |
                             (opt->follow ? 0 : O_NOFOLLOW);
                pre_fd = openat(dirfd, name, cflags);
                if (pre_fd < 0) {
                    int err = errno;
                    if (err == EINTR && stop_requested(ctx))
                        ;
                    else
                        report_dir_error(ctx, w, disp_entry, err);
                    ok = false;
                }
            }
            if (ok) {
                struct work_item *child = work_item_new();
                child->fs_path = xstrdup(fs_entry);
                child->disp_path = xstrdup(disp_entry);
                child->depth = depth;
                child->is_root = false;
                child->ignore_loaded = false;
                child->root_idx = it->root_idx;
                child->start_off = 0;
                child->ignore = ignore_set_ref(cur_set);
                child->in_git_repo = git_for_children;
                child->chain = id_node_ref(cur_chain);
                child->dirfd = pre_fd;
                child->root_dev = it->root_dev;
                child->root_dev_set = it->root_dev_set;
                ctx_submit(ctx, w, child);
            }
        }
    }
}

static void process_item(struct worker *w, struct work_item *it) {
    struct traverse_ctx *ctx = w->ctx;
    const struct options *opt = ctx->opt;
    if (stop_requested(ctx))
        return;

    if (it->batch_dents) {
        int dirfd = it->dirfd;
        it->dirfd = -1;
        if (dirfd < 0)
            dirfd = open(it->fs_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dirfd < 0) {
            const char *epath = (it->disp_path && *it->disp_path)
                                  ? it->disp_path : it->fs_path;
            report_dir_error(ctx, w, epath, errno);
            return;
        }
        struct ignore_set *set = it->ignore_loaded ? it->ignore : NULL;
        process_dens(w, it, dirfd, (struct dent_ref *)it->batch_dents,
                     it->batch_count, set, it->in_git_repo, it->chain);
        close(dirfd);
        return;
    }

    bool path_long = strlen(it->fs_path) >= FND_PATH_FD_THRESHOLD;

    if (opt->find_mode && it->is_root) {
        struct statx rstx;
        int flags = (int)root_stat_flags(opt);
        if (statx(AT_FDCWD, it->fs_path, flags, STATX_BASIC_STATS, &rstx) == 0) {
            unsigned k = kind_from_mode(rstx.stx_mode);
            if (!entry_is_dir_kind(k)) {
                (void)process_root_entry(w, it, &rstx, k);
                return;
            }
            bool pruned = false;
            if (!stop_requested(ctx))
                pruned = process_root_entry(w, it, &rstx, k);
            if (pruned || stop_requested(ctx))
                return;
        }
    }

    int dirfd;
    if (it->dirfd >= 0) {
        dirfd = it->dirfd;
        it->dirfd = -1;
    } else {
        dirfd = open(it->fs_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    }
    if (dirfd < 0) {
        int err = errno;
        if (err == EINTR && stop_requested(ctx))
            return;
        if (opt->find_mode && it->is_root && err == ENOTDIR) {
            struct statx rstx;
            int flags = (int)root_stat_flags(opt);
            if (statx(AT_FDCWD, it->fs_path, flags, STATX_BASIC_STATS, &rstx) == 0) {
                process_root_entry(w, it, &rstx, kind_from_mode(rstx.stx_mode));
                return;
            }
        }
        const char *epath = (it->disp_path && *it->disp_path) ? it->disp_path
                                                              : it->fs_path;
        report_dir_error(ctx, w, epath, err);
        return;
    }
    w->stats.dirs_opened++;

    struct id_node *cur_chain = it->chain;
    bool own_chain = false;
    if ((opt->follow || (opt->follow_cmdline && it->is_root) ||
         opt->one_file_system)) {
        struct stat st;
        if (fstat(dirfd, &st) == 0) {
            if (opt->one_file_system) {
                if (!it->root_dev_set) {
                    it->root_dev = (uint64_t)st.st_dev;
                    it->root_dev_set = true;
                } else if (!it->is_root && (uint64_t)st.st_dev != it->root_dev) {
                    close(dirfd);
                    return;
                }
            }
            if (opt->follow || (opt->follow_cmdline && it->is_root)) {
                if (id_chain_contains(it->chain, (uint64_t)st.st_dev,
                                      (uint64_t)st.st_ino)) {
                    if (opt->find_mode)
                        report_error(ctx, w,
                                     (it->disp_path && *it->disp_path) ? it->disp_path
                                                                      : it->fs_path,
                                     ELOOP);
                    close(dirfd);
                    return;
                }
                cur_chain = id_node_new(it->chain, (uint64_t)st.st_dev,
                                        (uint64_t)st.st_ino);
                own_chain = true;
            }
        }
    }

    struct ignore_set *cur_set = NULL;
    bool in_git = it->in_git_repo;
    bool ignore_ready = false;
    struct ignore_config ic = { opt->require_git, opt->ignore_parent,
                                opt->ignore_files, opt->n_ignore_files,
                                opt->global_ignore };
    bool need_prepare_root = opt->ignore_enabled && it->is_root &&
                             !it->ignore_loaded;
    if (opt->ignore_enabled && it->ignore_loaded) {
        cur_set = ignore_set_ref(it->ignore);
        ignore_ready = true;
    }

    if (it->depth >= opt->max_depth)
        goto cleanup;

    bool use_batch = false;
    uint32_t batch_threshold = opt->shard_chunk < 512 ? opt->shard_chunk : 512;
    if (batch_threshold == 0)
        batch_threshold = 1;
    size_t batch_sz = opt->shard_chunk;
    if (batch_sz > BATCH_DENTS_MAX)
        batch_sz = BATCH_DENTS_MAX;
    if (batch_sz < 256)
        batch_sz = 256;
    bool measure = measure_timings(ctx);
    if (!w->dent_buf) {
        w->dent_cap = DENT_INIT_SIZE;
        w->dent_buf = xmalloc(w->dent_cap);
    }

    for (;;) {
        if (stop_requested(ctx))
            break;
        uint64_t t_scan0 = measure ? now_monotonic_ns() : 0;
        size_t read_sz = w->dent_cap;
        ssize_t n = syscall(SYS_getdents64, dirfd, w->dent_buf, read_sz);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            if (measure)
                w->stats.ns_scan += now_monotonic_ns() - t_scan0;
            report_dir_error(ctx, w,
                             (it->disp_path && *it->disp_path) ? it->disp_path
                                                               : it->fs_path,
                             errno);
            break;
        }
        w->stats.getdents_calls++;
        if (n == 0) {
            if (measure)
                w->stats.ns_scan += now_monotonic_ns() - t_scan0;
            break;
        }
        if ((size_t)n >= read_sz * 3 / 4 && w->dent_cap < DENT_BUF_SIZE) {
            w->dent_cap = DENT_BUF_SIZE;
            w->dent_buf = xrealloc(w->dent_buf, w->dent_cap);
        }

        size_t cnt = 0;
        size_t pos = 0;
        bool saw_git = false;
        unsigned ign_mask = 0;
        while (pos + offsetof(struct linux_dirent64, d_name) + 1 <= (size_t)n) {
            struct linux_dirent64 *de = (void *)(w->dent_buf + pos);
            if (de->d_reclen < offsetof(struct linux_dirent64, d_name) + 1 ||
                pos + de->d_reclen > (size_t)n)
                break;
            const char *nm = de->d_name;
            size_t nmlen = strnlen(nm, de->d_reclen -
                                       offsetof(struct linux_dirent64, d_name));
            if ((nmlen == 1 && nm[0] == '.') ||
                (nmlen == 2 && nm[0] == '.' && nm[1] == '.')) {
                pos += de->d_reclen;
                continue;
            }
            if (opt->ignore_enabled && nmlen >= 4 && nm[0] == '.') {
                if (nmlen == 4 && memcmp(nm, ".git", 4) == 0) {
                    saw_git = true;
                    ign_mask |= IGN_PRESENT_GIT;
                } else if (nmlen == 10 && memcmp(nm, ".gitignore", 10) == 0) {
                    ign_mask |= IGN_PRESENT_GITIGNORE;
                } else if (nmlen == 7 && memcmp(nm, ".ignore", 7) == 0) {
                    ign_mask |= IGN_PRESENT_IGNORE;
                } else if (nmlen == 9 && memcmp(nm, ".fdignore", 9) == 0) {
                    ign_mask |= IGN_PRESENT_FDIGNORE;
                }
            }
            if (cnt < MAX_DENTS) {
                if (cnt >= w->dents_cap) {
                    size_t ncap = w->dents_cap ? w->dents_cap * 2 : 1024;
                    if (ncap > MAX_DENTS)
                        ncap = MAX_DENTS;
                    w->dents = xrealloc(w->dents,
                                        ncap * sizeof(*w->dents));
                    w->dents_cap = ncap;
                }
                w->dents[cnt].name = nm;
                w->dents[cnt].name_len = nmlen;
                w->dents[cnt].d_off = de->d_off;
                w->dents[cnt].ino = de->d_ino;
                w->dents[cnt].d_type = de->d_type;
                cnt++;
            }
            pos += de->d_reclen;
        }

        if (opt->ignore_enabled && !ignore_ready && cnt > 0) {
            if (need_prepare_root) {
                struct ignore_set *parent_set =
                    ignore_set_prepare_root(it->fs_path, &ic, &in_git);
                it->ignore = parent_set;
                it->in_git_repo = in_git;
                need_prepare_root = false;
            }
            bool complete = (cnt < MAX_DENTS) &&
                            ((size_t)n < read_sz - 1024);
            unsigned mask = complete ? ign_mask : IGN_PRESENT_ALL;
            cur_set = ignore_set_enter_mask(it->ignore, it->fs_path, dirfd,
                                            &in_git, &ic, mask);
            ignore_ready = true;
        }
        bool git_for_children = in_git || saw_git;
        if (measure)
            w->stats.ns_scan += now_monotonic_ns() - t_scan0;

        size_t effective = cnt;
        if (!use_batch && effective >= batch_threshold && ctx->nthreads > 1 &&
            !path_long && opt->shard_chunk > 0 &&
            it->depth < opt->max_depth)
            use_batch = true;

        if (use_batch) {
            for (size_t start = 0; start < effective; start += batch_sz) {
                size_t bcount = effective - start;
                if (bcount > batch_sz)
                    bcount = batch_sz;
                size_t names_len = 0;
                for (size_t j = 0; j < bcount; j++)
                    names_len += w->dents[start + j].name_len + 1;
                struct work_item *b = work_item_new();
                b->fs_path = xstrdup(it->fs_path);
                b->disp_path = xstrdup(it->disp_path);
                b->depth = it->depth;
                b->is_root = it->is_root;
                b->root_idx = it->root_idx;
                b->ignore_loaded = true;
                b->ignore = ignore_set_ref(cur_set);
                b->in_git_repo = git_for_children;
                b->chain = id_node_ref(cur_chain);
                b->root_dev = it->root_dev;
                b->root_dev_set = it->root_dev_set;
                b->batch_count = bcount;
                b->batch_names = xmalloc(names_len ? names_len : 1);
                b->batch_dents = xcalloc(bcount, sizeof(struct dent_ref));
                struct dent_ref *bd = b->batch_dents;
                char *np = b->batch_names;
                for (size_t j = 0; j < bcount; j++) {
                    struct dent_ref *src = &w->dents[start + j];
                    memcpy(np, src->name, src->name_len);
                    np[src->name_len] = '\0';
                    bd[j].name = np;
                    bd[j].name_len = src->name_len;
                    bd[j].d_off = src->d_off;
                    bd[j].ino = src->ino;
                    bd[j].d_type = src->d_type;
                    np += src->name_len + 1;
                }
                b->dirfd = dup(dirfd);
                ctx_submit(ctx, NULL, b);
            }
            continue;
        }

        if (effective > 0)
            process_dens(w, it, dirfd, w->dents, effective, cur_set,
                         git_for_children, cur_chain);
    }

cleanup:
    if (cur_set)
        ignore_set_unref(cur_set);
    if (own_chain)
        id_node_unref(cur_chain);
    close(dirfd);
}

static void worker_run_item(struct worker *w, struct work_item *it) {
    struct traverse_ctx *ctx = w->ctx;
    process_item(w, it);
    work_item_destroy(it);
    ctx_item_done(ctx);
}

static void worker_loop(struct worker *w) {
    struct traverse_ctx *ctx = w->ctx;
    uint64_t wall0 = now_monotonic_ns();
    for (;;) {
        if (stop_requested(ctx))
            break;
        struct work_item *it = NULL;
        if (worker_pop(w, &it)) {
            worker_run_item(w, it);
            continue;
        }
        if (atomic_load_explicit(&ctx->outstanding, memory_order_acquire) == 0)
            break;
        uint64_t idle0 = now_monotonic_ns();
        pthread_mutex_lock(&ctx->wake_lock);
        uint64_t gen = atomic_load_explicit(&ctx->wake_gen,
                                            memory_order_seq_cst);
        atomic_fetch_add_explicit(&ctx->sleepers, 1, memory_order_seq_cst);
        bool got = worker_pop(w, &it);
        if (!got && !stop_requested(ctx) &&
            atomic_load_explicit(&ctx->outstanding, memory_order_acquire) > 0) {
            while (atomic_load_explicit(&ctx->wake_gen,
                                        memory_order_seq_cst) == gen &&
                   !stop_requested(ctx) &&
                   atomic_load_explicit(&ctx->outstanding,
                                        memory_order_acquire) > 0) {
                pthread_cond_wait(&ctx->wake_cond, &ctx->wake_lock);
            }
        }
        atomic_fetch_sub_explicit(&ctx->sleepers, 1, memory_order_seq_cst);
        pthread_mutex_unlock(&ctx->wake_lock);
        if (got) {
            w->stats.ns_idle += now_monotonic_ns() - idle0;
            worker_run_item(w, it);
            continue;
        }
        w->stats.ns_idle += now_monotonic_ns() - idle0;
        if (stop_requested(ctx))
            break;
        if (atomic_load_explicit(&ctx->outstanding, memory_order_acquire) == 0)
            break;
    }
    uint64_t tf = now_monotonic_ns();
    out_buf_flush(&w->outbuf, &ctx->out);
    w->stats.ns_output += now_monotonic_ns() - tf;
    uint64_t wall = now_monotonic_ns() - wall0;
    w->stats.ns_worker_wall += wall;
    w->stats.ns_busy += wall - w->stats.ns_idle;
}

static void *worker_thread(void *arg) {
    struct worker *w = arg;
    worker_loop(w);
    return NULL;
}

static void ctx_spawn_helpers(struct traverse_ctx *ctx) {
    for (int i = 1; i < ctx->nthreads; i++) {
        if (pthread_create(&ctx->threads[i], NULL, worker_thread,
                           &ctx->workers[i]) != 0) {
            fprintf(stderr, "fnd: failed to create worker thread\n");
            ctx->threads[i] = 0;
        }
    }
}

static void worker_init(struct worker *w, struct traverse_ctx *ctx, int idx) {
    memset(w, 0, sizeof(*w));
    w->ctx = ctx;
    w->idx = idx;
    ws_init(&w->dq, LOCAL_DQ_CAP);
    w->dent_buf = NULL;
    w->dent_cap = 0;
    w->dents = NULL;
    w->dents_cap = 0;
    w->fs_cap = 0;
    w->fs_buf = NULL;
    w->disp_cap = 0;
    w->disp_buf = NULL;
    out_buf_init(&w->outbuf);
    regex_thread_init(&w->rx);
    (void)ctx;
}

static void worker_destroy(struct worker *w) {
    /* Free any remaining stolen items. */
    while (w->nstolen > 0)
        work_item_destroy(w->stolen[--w->nstolen]);
    struct work_item *it = NULL;
    while (ws_pop(&w->dq, &it))
        work_item_destroy(it);
    ws_destroy(&w->dq);
    uring_worker_exit(&w->uw);
    regex_thread_free(&w->rx);
    out_buf_free(&w->outbuf);
    free(w->dent_buf);
    free(w->dents);
    free(w->fs_buf);
    free(w->disp_buf);
    free(w->stat_names);
    free(w->batch_stx);
    free(w->batch_err);
    free(w->target_names);
    free(w->target_stx);
    free(w->target_err);
    free(w->target_idx);
}

static bool stats_json_requested(void) {
    const char *env = getenv("FND_STATS_JSON");
    return env && strcmp(env, "1") == 0;
}

static void print_stats(const struct options *opt, const struct worker_stats *s,
                        int nthreads, double ms) {
    double scan_ms = (double)s->ns_scan / 1e6;
    double match_ms = (double)s->ns_match / 1e6;
    double stat_ms = (double)s->ns_stat / 1e6;
    double output_ms = (double)s->ns_output / 1e6;
    double denom = ms > 0.0 ? ms * 1e6 * (double)nthreads : 1.0;
    double util = (double)s->ns_busy / denom * 100.0;
    if (util > 100.0)
        util = 100.0;
    if (stats_json_requested()) {
        fprintf(stderr,
                "fnd stats-json: {\"threads\":%d,\"time_ms\":%.3f,"
                "\"dirs\":%llu,\"getdents\":%llu,\"entries\":%llu,"
                "\"statx_sync\":%llu,\"statx_uring_req\":%llu,"
                "\"statx_uring_batches\":%llu,\"uring_fallbacks\":%llu,"
                "\"outputs\":%llu,\"errors\":%llu,\"err_enoent\":%llu,"
                "\"err_eacces\":%llu,\"err_eloop\":%llu,\"err_other\":%llu,"
                "\"pruned_dirs\":%llu,\"pruned_entries\":%llu,"
                "\"phase_scan_ms\":%.3f,\"phase_match_ms\":%.3f,"
                "\"phase_statx_ms\":%.3f,\"phase_output_ms\":%.3f,"
                "\"utilization_pct\":%.1f}\n",
                nthreads, ms,
                (unsigned long long)s->dirs_opened,
                (unsigned long long)s->getdents_calls,
                (unsigned long long)s->entries_scanned,
                (unsigned long long)s->statx_sync,
                (unsigned long long)s->statx_uring_requests,
                (unsigned long long)s->statx_uring_batches,
                (unsigned long long)s->uring_fallbacks,
                (unsigned long long)s->outputs,
                (unsigned long long)s->errors,
                (unsigned long long)s->err_enoent,
                (unsigned long long)s->err_eacces,
                (unsigned long long)s->err_eloop,
                (unsigned long long)s->err_other,
                (unsigned long long)s->pruned_dirs,
                (unsigned long long)s->pruned_entries,
                scan_ms, match_ms, stat_ms, output_ms, util);
        return;
    }
    fprintf(stderr,
            "fnd stats: threads=%d time_ms=%.2f dirs=%llu getdents=%llu "
            "entries=%llu statx_sync=%llu statx_uring_req=%llu "
            "statx_uring_batches=%llu uring_fallbacks=%llu outputs=%llu "
            "errors=%llu err_enoent=%llu err_eacces=%llu err_eloop=%llu "
            "err_other=%llu pruned_dirs=%llu pruned_entries=%llu "
            "phase_scan_ms=%.2f phase_match_ms=%.2f phase_statx_ms=%.2f "
            "phase_output_ms=%.2f utilization_pct=%.1f\n",
            nthreads, ms,
            (unsigned long long)s->dirs_opened,
            (unsigned long long)s->getdents_calls,
            (unsigned long long)s->entries_scanned,
            (unsigned long long)s->statx_sync,
            (unsigned long long)s->statx_uring_requests,
            (unsigned long long)s->statx_uring_batches,
            (unsigned long long)s->uring_fallbacks,
            (unsigned long long)s->outputs,
            (unsigned long long)s->errors,
            (unsigned long long)s->err_enoent,
            (unsigned long long)s->err_eacces,
            (unsigned long long)s->err_eloop,
            (unsigned long long)s->err_other,
            (unsigned long long)s->pruned_dirs,
            (unsigned long long)s->pruned_entries,
            scan_ms, match_ms, stat_ms, output_ms, util);
    (void)opt;
}

static void debug_log(const char *fmt, ...) {
    const char *env = getenv("FND_DEBUG");
    if (!env || !*env || strcmp(env, "0") == 0)
        return;
    va_list ap;
    flockfile(stderr);
    fprintf(stderr, "fnd debug: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    funlockfile(stderr);
}

int traverse_run(const struct options *opt) {
    /* fd mode rejects roots that are not directories up front, reports them
       in fd style, and returns 1 only when no valid search path is left. */
    if (!opt->find_mode) {
        size_t valid = 0;
        for (size_t i = 0; i < opt->nroots; i++) {
            struct stat st;
            if (stat(opt->roots[i], &st) == 0 && S_ISDIR(st.st_mode)) {
                valid++;
                continue;
            }
            if (!opt->quiet)
                fprintf(stderr,
                        "[fd error]: Search path \"%s\" is not a directory.\n",
                        opt->roots[i]);
        }
        if (valid == 0) {
            if (!opt->quiet)
                fprintf(stderr, "[fd error]: No valid search paths given.\n");
            return 1;
        }
    }

    struct traverse_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.opt = opt;
    atomic_store_explicit(&g_signal_stop, 0, memory_order_relaxed);
    struct sigaction sa, old_int, old_term;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fnd_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, &old_int);
    sigaction(SIGTERM, &sa, &old_term);
    ctx.now_sec = now_realtime_ns() / 1000000000ull;
    uint64_t t0 = now_monotonic_ns();

    int nthreads = opt->threads > 0 ? opt->threads : available_cpus();
    if (nthreads < 1)
        nthreads = 1;
    int max_workers = available_cpus();
    if (max_workers < 1)
        max_workers = 1;
    /* Avoid oversubscribing available CPUs: explicit -j above the online /
       affinity CPU count only adds wakeup and cache-coherency overhead. */
    if (nthreads > max_workers)
        nthreads = max_workers;
    if (nthreads > 256)
        nthreads = 256;
    ctx.nthreads = nthreads;

    output_init(&ctx.out, opt);
    ctx.out.stop_flag = &ctx.stop;
    if (gethostname(ctx.hostname, sizeof(ctx.hostname) - 1) != 0)
        ctx.hostname[0] = '\0';
    else
        ctx.hostname[sizeof(ctx.hostname) - 1] = '\0';
    ctx.cwd_str = getcwd(NULL, 0);
    gq_init(&ctx.gq);
    pthread_mutex_init(&ctx.err_lock, NULL);
    pthread_mutex_init(&ctx.file_out_lock, NULL);
    pthread_mutex_init(&ctx.wake_lock, NULL);
    pthread_cond_init(&ctx.wake_cond, NULL);
    uring_global_init(&ctx.ug);
    debug_log("start threads=%d roots=%zu shard_chunk=%u uring_available=%d "
              "statx_ok=%d depth=%u simd=%s",
              nthreads, opt->nroots, opt->shard_chunk,
              atomic_load(&ctx.ug.available), atomic_load(&ctx.ug.statx_ok),
              ctx.ug.depth, fnd_simd_name());
    atomic_init(&ctx.outstanding, 0);
    atomic_init(&ctx.wake_gen, 0);
    atomic_init(&ctx.sleepers, 0);
    atomic_init(&ctx.stop, false);
    atomic_init(&ctx.quit, false);
    atomic_init(&ctx.results, 0);
    pthread_mutex_init(&ctx.delete_lock, NULL);
    ctx.root_disp_paths = opt->nroots ? xcalloc(opt->nroots, sizeof(char *)) : NULL;
    ctx.nroot_paths = opt->nroots;

    ctx.workers = xcalloc((size_t)nthreads, sizeof(*ctx.workers));
    ctx.threads = xcalloc((size_t)nthreads, sizeof(*ctx.threads));
    for (int i = 0; i < nthreads; i++)
        worker_init(&ctx.workers[i], &ctx, i);

    /* Initialize root tasks. */
    for (size_t i = 0; i < opt->nroots; i++) {
        const char *root = opt->roots[i];
        if (!opt->find_mode) {
            struct stat st;
            if (stat(root, &st) != 0 || !S_ISDIR(st.st_mode))
                continue;
        }
        char *fs_abs = lexical_abs(root);
        char *disp;
        if (opt->find_mode)
            disp = path_trim_slashes(root);
        else if (opt->implicit_root)
            disp = xstrdup(".");
        else
            disp = path_trim_slashes(root);

        struct work_item *it = work_item_new();
        it->fs_path = fs_abs;
        it->disp_path = disp;
        it->depth = 0;
        it->is_root = true;
        it->ignore_loaded = false;
        it->root_idx = (int)i;
        it->start_off = 0;
        it->ignore = NULL;
        it->in_git_repo = false;
        ctx.root_disp_paths[i] = xstrdup(disp);
        ctx_submit(&ctx, NULL, it);
    }

    if (opt->max_results == 0)
        atomic_store(&ctx.stop, true);

    ctx.workers_ready = true;
    ctx.helpers_started = (nthreads == 1);
    /* Run worker 0 on the calling thread. Helpers are created lazily on the
       first additional work submission, so trivial directories avoid thread
       startup costs while large directories still get parallelism. */
    worker_loop(&ctx.workers[0]);
    for (int i = 1; i < nthreads; i++) {
        if (ctx.threads[i])
            pthread_join(ctx.threads[i], NULL);
    }

    /* Strict -depth: evaluate deferred directories after children. */
    flush_deferred_evals(&ctx);

    /* Flush batched -exec/-X commands and deferred directory deletions. */
    struct action_env flush_env = { nthreads > 0 ? &ctx.workers[0] : NULL };
    int exec_concurrency = opt->threads > 0 ? opt->threads : available_cpus();
    if (opt->fd_exec)
        flush_exec_spec(&flush_env, opt->fd_exec, opt->batch_size, false, 1);
    flush_expr_execs(opt->expr, &flush_env, opt->batch_size,
                     opt->parallel_exec, exec_concurrency);
    flush_deferred_deletes(&ctx);

    /* Gather stats. */
    struct worker_stats total;
    memset(&total, 0, sizeof(total));
    for (int i = 0; i < nthreads; i++) {
        struct worker_stats *s = &ctx.workers[i].stats;
        total.dirs_opened += s->dirs_opened;
        total.getdents_calls += s->getdents_calls;
        total.entries_scanned += s->entries_scanned;
        total.statx_sync += s->statx_sync;
        total.statx_uring_requests += s->statx_uring_requests;
        total.statx_uring_batches += s->statx_uring_batches;
        total.uring_fallbacks += s->uring_fallbacks;
        total.outputs += s->outputs;
        total.errors += s->errors;
        total.err_enoent += s->err_enoent;
        total.err_eacces += s->err_eacces;
        total.err_eloop += s->err_eloop;
        total.err_other += s->err_other;
        total.pruned_dirs += s->pruned_dirs;
        total.pruned_entries += s->pruned_entries;
        total.ns_scan += s->ns_scan;
        total.ns_match += s->ns_match;
        total.ns_stat += s->ns_stat;
        total.ns_output += s->ns_output;
        total.ns_worker_wall += s->ns_worker_wall;
        total.ns_idle += s->ns_idle;
        total.ns_busy += s->ns_busy;
    }
    total.errors += ctx.post_errors;
    total.err_other += ctx.post_errors;

    for (int i = 0; i < nthreads; i++)
        worker_destroy(&ctx.workers[i]);
    free(ctx.workers);
    free(ctx.threads);

    /* Drain anything left in the global queue. */
    struct work_item *leftover = NULL;
    while (gq_pop(&ctx.gq, &leftover))
        work_item_destroy(leftover);

    uint64_t t1 = now_monotonic_ns();
    double ms = (double)(t1 - t0) / 1e6;
    if (opt->stats || stats_json_requested())
        print_stats(opt, &total, nthreads, ms);
    debug_log("done threads=%d time_ms=%.2f entries=%llu errors=%llu",
              nthreads, ms, (unsigned long long)total.entries_scanned,
              (unsigned long long)total.errors);

    for (size_t i = 0; i < ctx.nroot_paths; i++)
        free(ctx.root_disp_paths[i]);
    free(ctx.root_disp_paths);
    free(ctx.cwd_str);
    pthread_mutex_destroy(&ctx.delete_lock);
    pthread_mutex_destroy(&ctx.file_out_lock);
    pthread_mutex_destroy(&ctx.err_lock);
    pthread_cond_destroy(&ctx.wake_cond);
    pthread_mutex_destroy(&ctx.wake_lock);
    gq_destroy(&ctx.gq);
    output_destroy(&ctx.out);
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGTERM, &old_term, NULL);
    int sig = atomic_load_explicit(&g_signal_stop, memory_order_relaxed);
    if (sig != 0)
        return 128 + sig;
    if (atomic_load_explicit(&ctx.out.pipe_error, memory_order_relaxed))
        return 1;
    return total.errors > 0 ? 1 : 0;
}
