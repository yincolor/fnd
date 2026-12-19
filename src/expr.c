#include "expr.h"
#include "util.h"
#include "fastscan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <pwd.h>
#include <grp.h>
#include <time.h>
#include <stdarg.h>

struct pred *pred_new(enum pred_kind kind) {
    struct pred *p = xcalloc(1, sizeof(*p));
    p->kind = kind;
    return p;
}

struct pred *pred_true(void) {
    return pred_new(PRED_TRUE);
}

struct pred *pred_false(void) {
    return pred_new(PRED_FALSE);
}

struct pred *pred_glob(enum pred_kind kind, const char *pattern, bool ci,
                       bool path_mode) {
    struct pred *p = pred_new(kind);
    glob_init(&p->u.glob, pattern, ci, path_mode);
    return p;
}

struct pred *pred_fixed(bool path, const char *literal, bool ci) {
    struct pred *p = pred_new(path ? PRED_FIXED_PATH : PRED_FIXED_BASENAME);
    p->u.fixed.lit = xstrdup(literal);
    p->u.fixed.len = strlen(literal);
    p->u.fixed.ci = ci;
    return p;
}

struct pred *pred_regex(bool path, const char *pattern, bool ci, char **errmsg) {
    struct pred *p = pred_new(path ? PRED_REGEX_PATH : PRED_REGEX_BASENAME);
    if (!regex_init(&p->u.rx, pattern, ci, errmsg)) {
        free(p);
        return NULL;
    }
    return p;
}

struct pred *pred_type(uint32_t kind_mask, bool want_exec, bool want_empty) {
    struct pred *p = pred_new(PRED_TYPE);
    p->u.type.kind_mask = kind_mask;
    p->u.type.want_exec = want_exec;
    p->u.type.want_empty = want_empty;
    return p;
}

struct pred *pred_size(enum cmp_op cmp, uint64_t n, uint64_t unit, bool find_round) {
    struct pred *p = pred_new(PRED_SIZE);
    p->u.size.cmp = cmp;
    p->u.size.n = n;
    p->u.size.unit = unit ? unit : 1;
    p->u.size.find_round = find_round;
    p->u.size.files_only = false;
    return p;
}

struct pred *pred_age(enum cmp_op cmp, int64_t value, uint64_t unit_sec, bool floor_div) {
    struct pred *p = pred_new(PRED_AGE);
    p->u.age.cmp = cmp;
    p->u.age.value = value;
    p->u.age.unit_sec = unit_sec ? unit_sec : 1;
    p->u.age.floor_div = floor_div;
    return p;
}

struct pred *pred_perm(uint32_t mode, int op) {
    struct pred *p = pred_new(PRED_PERM);
    p->u.perm.mode = mode;
    p->u.perm.op = (int)op;
    return p;
}

struct pred *pred_empty(void) {
    return pred_new(PRED_EMPTY);
}

struct pred *pred_owner(bool uid_ok, uint32_t uid, bool uid_neg,
                        bool gid_ok, uint32_t gid, bool gid_neg) {
    struct pred *p = pred_new(PRED_OWNER);
    p->u.owner.uid_ok = uid_ok; p->u.owner.uid = uid; p->u.owner.uid_neg = uid_neg;
    p->u.owner.gid_ok = gid_ok; p->u.owner.gid = gid; p->u.owner.gid_neg = gid_neg;
    return p;
}

struct pred *pred_time_cmp(enum cmp_op cmp, int64_t sec, long nsec) {
    return pred_time_cmp_field(cmp, sec, nsec, 0);
}

struct pred *pred_time_cmp_field(enum cmp_op cmp, int64_t sec, long nsec,
                                 int field) {
    struct pred *p = pred_new(PRED_TIME_CMP);
    p->u.timecmp.cmp = cmp;
    p->u.timecmp.sec = sec;
    p->u.timecmp.nsec = nsec;
    p->u.timecmp.field = field;
    return p;
}

struct pred *pred_links(enum cmp_op cmp, uint64_t n) {
    struct pred *p = pred_new(PRED_LINKS);
    p->u.num.cmp = cmp; p->u.num.n = n;
    return p;
}

struct pred *pred_inum(enum cmp_op cmp, uint64_t n) {
    struct pred *p = pred_new(PRED_INUM);
    p->u.num.cmp = cmp; p->u.num.n = n;
    return p;
}

struct pred *pred_samefile(uint64_t dev, uint64_t ino) {
    struct pred *p = pred_new(PRED_SAMEFILE);
    p->u.samefile.dev = dev; p->u.samefile.ino = ino;
    return p;
}

struct pred *pred_printf(const char *fmt) {
    struct pred *p = pred_new(PRED_PRINTF);
    p->u.fmt = xstrdup(fmt ? fmt : "");
    return p;
}

struct pred *pred_fprint(enum pred_kind kind, const char *path, const char *fmt) {
    struct pred *p = pred_new(kind);
    p->u.fout.path = xstrdup(path ? path : "");
    p->u.fout.fmt = fmt ? xstrdup(fmt) : NULL;
    return p;
}

struct pred *pred_exec(struct exec_spec *spec) {
    struct pred *p = pred_new(PRED_EXEC);
    p->u.exec = spec;
    return p;
}

struct exec_spec *exec_spec_new(bool batch, bool execdir, bool append_if_missing,
                                char **argv, size_t argc) {
    struct exec_spec *s = xcalloc(1, sizeof(*s));
    s->batch = batch;
    s->execdir = execdir;
    s->append_if_missing = append_if_missing;
    s->argc = argc;
    s->argv = xcalloc(argc ? argc : 1, sizeof(char *));
    for (size_t i = 0; i < argc; i++) {
        s->argv[i] = xstrdup(argv[i]);
        if (strstr(argv[i], "{}"))
            s->has_placeholder = true;
    }
    pthread_mutex_init(&s->lock, NULL);
    return s;
}

void exec_spec_free(struct exec_spec *s) {
    if (!s)
        return;
    for (size_t i = 0; i < s->argc; i++)
        free(s->argv[i]);
    free(s->argv);
    for (size_t i = 0; i < s->npending; i++) {
        free(s->pending[i]);
        if (s->pending_dirs)
            free(s->pending_dirs[i]);
    }
    free(s->pending);
    free(s->pending_dirs);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

void pred_free(struct pred *p) {
    if (!p)
        return;
    switch (p->kind) {
    case PRED_GLOB_BASENAME:
    case PRED_GLOB_PATH:
        glob_free(&p->u.glob);
        break;
    case PRED_FIXED_BASENAME:
    case PRED_FIXED_PATH:
        free(p->u.fixed.lit);
        break;
    case PRED_REGEX_BASENAME:
    case PRED_REGEX_PATH:
        regex_free(&p->u.rx);
        break;
    case PRED_EXT_SET:
        for (size_t i = 0; i < p->u.exts.n; i++)
            free(p->u.exts.exts[i]);
        free(p->u.exts.exts);
        break;
    case PRED_PRINTF:
        free(p->u.fmt);
        break;
    case PRED_FPRINT:
    case PRED_FPRINT0:
    case PRED_FPRINTF:
        free(p->u.fout.path);
        free(p->u.fout.fmt);
        break;
    case PRED_EXEC:
        exec_spec_free(p->u.exec);
        break;
    default:
        break;
    }
    free(p);
}

static int pred_cost(const struct pred *p) {
    switch (p->kind) {
    case PRED_TRUE:
    case PRED_FALSE: return 0;
    case PRED_EXT_SET: return 8;
    case PRED_GLOB_BASENAME:
    case PRED_GLOB_PATH:
    case PRED_FIXED_BASENAME:
    case PRED_FIXED_PATH: return 10;
    case PRED_TYPE: return 20;
    case PRED_REGEX_BASENAME:
    case PRED_REGEX_PATH: return 35;
    case PRED_SIZE:
    case PRED_AGE:
    case PRED_PERM:
    case PRED_OWNER:
    case PRED_TIME_CMP:
    case PRED_LINKS:
    case PRED_INUM:
    case PRED_SAMEFILE: return 100;
    case PRED_EMPTY: return 150;
    case PRED_PRUNE: return 300;
    case PRED_PRINT:
    case PRED_PRINT0: return 900;
    case PRED_PRINTF:
    case PRED_FPRINT:
    case PRED_FPRINT0:
    case PRED_FPRINTF:
    case PRED_LS: return 920;
    case PRED_DELETE:
    case PRED_EXEC: return 950;
    case PRED_QUIT: return 990;
    }
    return 50;
}

int expr_cost(const struct expr *e) {
    if (!e)
        return 0;
    return e->cost;
}

struct expr *expr_pred(struct pred *p) {
    struct expr *e = xcalloc(1, sizeof(*e));
    e->type = EXPR_PRED;
    e->pred = p;
    e->cost = pred_cost(p);
    return e;
}

struct expr *expr_not(struct expr *child) {
    struct expr *e = xcalloc(1, sizeof(*e));
    e->type = EXPR_NOT;
    e->kids = xmalloc(sizeof(*e->kids));
    e->kids[0] = child;
    e->nkids = 1;
    e->cost = expr_cost(child) + 1;
    return e;
}

static bool pred_has_side_effect(const struct pred *p) {
    if (!p)
        return false;
    switch (p->kind) {
    case PRED_PRUNE:
    case PRED_PRINT:
    case PRED_PRINT0:
    case PRED_DELETE:
    case PRED_QUIT:
    case PRED_PRINTF:
    case PRED_FPRINT:
    case PRED_FPRINT0:
    case PRED_FPRINTF:
    case PRED_LS:
    case PRED_EXEC:
        return true;
    default:
        return false;
    }
}

static bool expr_has_side_effects(const struct expr *e) {
    if (!e)
        return false;
    if (e->type == EXPR_PRED)
        return pred_has_side_effect(e->pred);
    for (size_t i = 0; i < e->nkids; i++) {
        if (expr_has_side_effects(e->kids[i]))
            return true;
    }
    return false;
}

static int cmp_expr_cost(const void *a, const void *b) {
    const struct expr *ea = *(const struct expr *const *)a;
    const struct expr *eb = *(const struct expr *const *)b;
    return expr_cost(ea) - expr_cost(eb);
}

struct expr *expr_and(struct expr **kids, size_t n) {
    if (n == 0) {
        free(kids);
        return expr_pred(pred_true());
    }
    if (n == 1) {
        struct expr *e = kids[0];
        free(kids);
        return e;
    }
    struct expr *e = xcalloc(1, sizeof(*e));
    e->type = EXPR_AND;
    e->kids = kids;
    e->nkids = n;
    bool has_side = false;
    for (size_t i = 0; i < n; i++)
        has_side = has_side || expr_has_side_effects(kids[i]);
    if (!has_side)
        qsort(kids, n, sizeof(*kids), cmp_expr_cost);
    int cost = 0;
    for (size_t i = 0; i < n; i++)
        cost += expr_cost(kids[i]);
    e->cost = cost;
    return e;
}

struct expr *expr_or(struct expr **kids, size_t n) {
    if (n == 0) {
        free(kids);
        return expr_pred(pred_false());
    }
    if (n == 1) {
        struct expr *e = kids[0];
        free(kids);
        return e;
    }
    struct expr *e = xcalloc(1, sizeof(*e));
    e->type = EXPR_OR;
    e->kids = kids;
    e->nkids = n;
    bool has_side = false;
    for (size_t i = 0; i < n; i++)
        has_side = has_side || expr_has_side_effects(kids[i]);
    if (!has_side)
        qsort(kids, n, sizeof(*kids), cmp_expr_cost);
    int cost = 0;
    for (size_t i = 0; i < n; i++)
        cost += expr_cost(kids[i]);
    e->cost = cost;
    return e;
}

void expr_free(struct expr *e) {
    if (!e)
        return;
    if (e->type == EXPR_PRED) {
        pred_free(e->pred);
    } else {
        for (size_t i = 0; i < e->nkids; i++)
            expr_free(e->kids[i]);
        free(e->kids);
    }
    free(e);
}

bool expr_requires_stat(const struct expr *e) {
    if (!e)
        return false;
    if (e->type == EXPR_PRED) {
        switch (e->pred->kind) {
        case PRED_SIZE:
        case PRED_AGE:
        case PRED_PERM:
        case PRED_EMPTY:
        case PRED_OWNER:
        case PRED_TIME_CMP:
        case PRED_LINKS:
        case PRED_INUM:
        case PRED_SAMEFILE:
        case PRED_PRINTF:
        case PRED_FPRINTF:
        case PRED_LS:
        case PRED_DELETE:
        case PRED_EXEC:
            return true;
        case PRED_TYPE:
            return e->pred->u.type.want_exec || e->pred->u.type.want_empty;
        default:
            return false;
        }
    }
    for (size_t i = 0; i < e->nkids; i++) {
        if (expr_requires_stat(e->kids[i]))
            return true;
    }
    return false;
}

bool expr_needs_symlink_target(const struct expr *e) {
    if (!e)
        return false;
    if (e->type == EXPR_PRED) {
        if (e->pred->kind == PRED_SIZE)
            return e->pred->u.size.files_only;
        return e->pred->kind == PRED_PRINTF ||
               e->pred->kind == PRED_FPRINTF ||
               e->pred->kind == PRED_LS;
    }
    for (size_t i = 0; i < e->nkids; i++) {
        if (expr_needs_symlink_target(e->kids[i]))
            return true;
    }
    return false;
}

struct statx *eval_get_stat(struct eval_ctx *ctx) {
    if (ctx->st_valid)
        return ctx->stx;
    if (ctx->st_failed)
        return NULL;
    int rc;
    if (ctx->stats)
        ctx->stats->statx_sync++;
    if (ctx->use_path_stat) {
        rc = statx(AT_FDCWD, ctx->fs_path, ctx->stat_flags,
                   STATX_BASIC_STATS, &ctx->stx_buf);
    } else {
        rc = statx(ctx->dirfd, ctx->stat_name, ctx->stat_flags,
                   STATX_BASIC_STATS, &ctx->stx_buf);
    }
    if (rc < 0) {
        ctx->st_failed = true;
        ctx->st_valid = false;
        ctx->stx = NULL;
        return NULL;
    }
    ctx->st_valid = true;
    ctx->st_failed = false;
    ctx->stx = &ctx->stx_buf;
    return ctx->stx;
}

bool eval_is_empty(struct eval_ctx *ctx, unsigned kind) {
    if (kind != KIND_DIR && kind != KIND_FILE)
        return false;
    if (kind != KIND_DIR) {
        struct statx *st = eval_get_stat(ctx);
        return st && st->stx_size == 0;
    }
    int fd;
    if (ctx->dirfd >= 0 && ctx->stat_name)
        fd = openat(ctx->dirfd, ctx->stat_name,
                    O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    else
        fd = open(ctx->fs_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[4096];
    bool empty = true;
    for (;;) {
        long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        size_t pos = 0;
        while (pos < (size_t)n) {
            struct /*linux_dirent64*/ {
                uint64_t d_ino;
                int64_t d_off;
                unsigned short d_reclen;
                unsigned char d_type;
                char d_name[];
            } *de = (void *)(buf + pos);
            if (de->d_reclen == 0)
                break;
            if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0) {
                empty = false;
                goto done;
            }
            pos += de->d_reclen;
        }
    }
done:
    close(fd);
    return empty;
}

static bool cmp_satisfied(enum cmp_op cmp, int64_t lhs, int64_t rhs) {
    switch (cmp) {
    case CMP_EQ: return lhs == rhs;
    case CMP_GT: return lhs > rhs;
    case CMP_LT: return lhs < rhs;
    case CMP_LE: return lhs <= rhs;
    case CMP_GE: return lhs >= rhs;
    }
    return false;
}


/* ------------------------------------------------------------------ */
/* printf/ls formatting helpers for find actions                       */
/* ------------------------------------------------------------------ */
struct fbuf {
    char *p;
    size_t n, cap;
};

static void fb_reserve(struct fbuf *b, size_t extra) {
    if (b->n >= PTRDIFF_MAX || extra > PTRDIFF_MAX - b->n - 1)
        abort();
    size_t need = b->n + extra + 1;
    if (need <= b->cap)
        return;
    size_t nc = b->cap ? b->cap : 256;
    while (nc < need) {
        if (nc > SIZE_MAX / 2) {
            nc = need;
            break;
        }
        nc *= 2;
    }
    b->p = xrealloc(b->p, nc);
    b->cap = nc;
}

static void fb_append(struct fbuf *b, const char *s, size_t n) {
    if (n == 0)
        return;
    fb_reserve(b, n);
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = '\0';
}

static void fb_puts(struct fbuf *b, const char *s) {
    fb_append(b, s, strlen(s));
}

static void fb_putc(struct fbuf *b, char c) {
    fb_append(b, &c, 1);
}

static void fb_printf(struct fbuf *b, const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n < sizeof(tmp)) {
        fb_append(b, tmp, (size_t)n);
        return;
    }
    char *big = xmalloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    fb_append(b, big, (size_t)n);
    free(big);
}

static char kind_char(unsigned kind) {
    switch (kind) {
    case KIND_FILE: return 'f';
    case KIND_DIR: return 'd';
    case KIND_SYMLINK: return 'l';
    case KIND_PIPE: return 'p';
    case KIND_SOCKET: return 's';
    case KIND_BLOCK: return 'b';
    case KIND_CHAR: return 'c';
    default: return '?';
    }
}

static char mode_type_char(uint32_t mode) {
    switch (mode & S_IFMT) {
    case S_IFREG: return '-';
    case S_IFDIR: return 'd';
    case S_IFLNK: return 'l';
    case S_IFIFO: return 'p';
    case S_IFSOCK: return 's';
    case S_IFBLK: return 'b';
    case S_IFCHR: return 'c';
    default: return '?';
    }
}

static char mode_find_char(uint32_t mode) {
    switch (mode & S_IFMT) {
    case S_IFREG: return 'f';
    case S_IFDIR: return 'd';
    case S_IFLNK: return 'l';
    case S_IFIFO: return 'p';
    case S_IFSOCK: return 's';
    case S_IFBLK: return 'b';
    case S_IFCHR: return 'c';
    default: return '?';
    }
}

static void mode_string(uint32_t mode, char out[11]) {
    out[0] = mode_type_char(mode);
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        out[i + 1] = (mode & (0400u >> i)) ? rwx[i] : '-';
    if (mode & 04000) out[3] = (out[3] == 'x') ? 's' : 'S';
    if (mode & 02000) out[6] = (out[6] == 'x') ? 's' : 'S';
    if (mode & 01000) out[9] = (out[9] == 'x') ? 't' : 'T';
    out[10] = '\0';
}

static void append_user(struct fbuf *b, uint32_t uid) {
    struct passwd pw, *res = NULL;
    char buf[16384];
    if (getpwuid_r((uid_t)uid, &pw, buf, sizeof(buf), &res) == 0 && res) {
        fb_puts(b, res->pw_name);
    } else {
        fb_printf(b, "%u", uid);
    }
}

static void append_group(struct fbuf *b, uint32_t gid) {
    struct group gr, *res = NULL;
    char buf[16384];
    if (getgrgid_r((gid_t)gid, &gr, buf, sizeof(buf), &res) == 0 && res) {
        fb_puts(b, res->gr_name);
    } else {
        fb_printf(b, "%u", gid);
    }
}

static void append_field(struct fbuf *b, const char *s, int width, bool left) {
    size_t len = strlen(s);
    if (!left && width > (int)len) {
        for (int i = (int)len; i < width; i++) fb_putc(b, ' ');
    }
    fb_append(b, s, len);
    if (left && width > (int)len) {
        for (int i = (int)len; i < width; i++) fb_putc(b, ' ');
    }
}

static void append_dirname(struct fbuf *b, const char *path, size_t len) {
    size_t end = len;
    while (end > 1 && path[end - 1] == '/')
        end--;
    size_t slash = end;
    while (slash > 0 && path[slash - 1] != '/')
        slash--;
    if (slash == 0) {
        fb_putc(b, '.');
    } else if (slash == 1) {
        fb_putc(b, '/');
    } else {
        size_t n = slash - 1;
        while (n > 1 && path[n - 1] == '/')
            n--;
        fb_append(b, path, n);
    }
}

static void append_relative_root(struct fbuf *b, const struct eval_ctx *ctx) {
    const char *p = ctx->path;
    size_t plen = ctx->path_len;
    const char *r = ctx->root_disp ? ctx->root_disp : ".";
    size_t rlen = ctx->root_disp_len ? ctx->root_disp_len : strlen(r);
    while (rlen > 1 && r[rlen - 1] == '/')
        rlen--;
    if (rlen == 1 && r[0] == '.') {
        if (plen == 1 && p[0] == '.')
            return;
        if (plen >= 2 && p[0] == '.' && p[1] == '/') {
            fb_append(b, p + 2, plen - 2);
            return;
        }
        fb_append(b, p, plen);
        return;
    }
    if (rlen == 1 && r[0] == '/') {
        if (plen > 1 && p[0] == '/')
            fb_append(b, p + 1, plen - 1);
        return;
    }
    if (plen > rlen && memcmp(p, r, rlen) == 0 && p[rlen] == '/') {
        fb_append(b, p + rlen + 1, plen - rlen - 1);
    } else if (plen == rlen && memcmp(p, r, rlen) == 0) {
        /* root itself: empty relative path */
    } else {
        fb_append(b, p, plen);
    }
}

static const struct statx *get_target_stat(struct eval_ctx *ctx,
                                           struct statx *tmp, bool *ok) {
    *ok = false;
    if (ctx->kind != KIND_SYMLINK)
        return NULL;
    if (ctx->target_valid) {
        *ok = ctx->target_stx != NULL;
        return ctx->target_stx;
    }
    if (ctx->target_failed)
        return NULL;
    if (ctx->stats)
        ctx->stats->statx_sync++;
    int rc;
    if (ctx->use_path_stat || ctx->dirfd < 0)
        rc = statx(AT_FDCWD, ctx->fs_path, 0, STATX_BASIC_STATS, tmp);
    else
        rc = statx(ctx->dirfd, ctx->stat_name, 0, STATX_BASIC_STATS, tmp);
    if (rc == 0) {
        *ok = true;
        return tmp;
    }
    return NULL;
}

static void append_symlink_target(struct fbuf *b, const struct eval_ctx *ctx) {
    if (ctx->kind != KIND_SYMLINK)
        return;
    char buf[4096];
    ssize_t n = -1;
    if (!ctx->use_path_stat && ctx->dirfd >= 0 && ctx->stat_name)
        n = readlinkat(ctx->dirfd, ctx->stat_name, buf, sizeof(buf) - 1);
    else
        n = readlink(ctx->fs_path, buf, sizeof(buf) - 1);
    if (n < 0)
        return;
    buf[n] = '\0';
    /* Truncate at first NUL just in case; length is explicit. */
    fb_append(b, buf, (size_t)n);
}

static void emit_action_bytes(struct eval_ctx *ctx, const char *data,
                              size_t len) {
    if (ctx->file_target && ctx->emit_file) {
        ctx->emit_file(ctx, ctx->file_target, data, len);
    } else if (ctx->emit_raw) {
        ctx->emit_raw(ctx, data, len);
    }
}

/* Emit path plus terminator in one logical record so concurrent -fprint/
   -fprint0 actions cannot interleave path bytes with newline/NUL bytes. */
static void emit_fprint_entry(struct eval_ctx *ctx, const char *file_path,
                              char term) {
    if (!ctx->emit_file)
        return;
    struct fbuf b = {0};
    fb_append(&b, ctx->path, ctx->path_len);
    fb_putc(&b, term);
    ctx->emit_file(ctx, file_path, b.p, b.n);
    free(b.p);
}

static void format_printf(struct eval_ctx *ctx, const char *fmt) {
    struct fbuf b = {0};
    struct statx *st = eval_get_stat(ctx);
    struct statx tstx;
    bool target_ok = false;
    const struct statx *tst = get_target_stat(ctx, &tstx, &target_ok);
    const char *f = fmt;
    while (*f) {
        if (*f == '\\') {
            f++;
            if (!*f) break;
            char c = *f++;
            switch (c) {
            case 'n': fb_putc(&b, '\n'); break;
            case 't': fb_putc(&b, '\t'); break;
            case 'r': fb_putc(&b, '\r'); break;
            case 'a': fb_putc(&b, '\a'); break;
            case 'b': fb_putc(&b, '\b'); break;
            case 'f': fb_putc(&b, '\f'); break;
            case 'v': fb_putc(&b, '\v'); break;
            case '0': fb_putc(&b, '\0'); break;
            case '\\': fb_putc(&b, '\\'); break;
            case 'c': goto done;
            default:
                if (c >= '0' && c <= '7') {
                    int v = c - '0';
                    for (int k = 0; k < 2 && *f >= '0' && *f <= '7'; k++)
                        v = v * 8 + (*f++ - '0');
                    fb_putc(&b, (char)v);
                } else {
                    fb_putc(&b, c);
                }
                break;
            }
            continue;
        }
        if (*f != '%') {
            fb_putc(&b, *f++);
            continue;
        }
        f++;
        if (!*f) break;
        if (*f == '%') {
            fb_putc(&b, '%');
            f++;
            continue;
        }
        bool left = false;
        int width = 0;
        bool width_overflow = false;
        const int max_width = 1 << 20;
        while (*f == '-' || *f == '+' || *f == ' ' || *f == '#' || *f == '0') {
            if (*f == '-') left = true;
            f++;
        }
        while (*f >= '0' && *f <= '9') {
            int d = *f - '0';
            if (width_overflow || width > (max_width - d) / 10)
                width_overflow = true;
            else
                width = width * 10 + d;
            f++;
        }
        if (width_overflow)
            width = 0;
        if (*f == '.') {
            f++;
            while (*f >= '0' && *f <= '9') f++;
        }
        if (!*f) break;
        char c = *f++;
        char num[64];
        switch (c) {
        case 'p':
            append_field(&b, ctx->path, width, left);
            break;
        case 'f':
            append_field(&b, ctx->name, width, left);
            break;
        case 'h': {
            struct fbuf h = {0};
            append_dirname(&h, ctx->path, ctx->path_len);
            append_field(&b, h.p ? h.p : ".", width, left);
            free(h.p);
            break;
        }
        case 'P': {
            struct fbuf r = {0};
            append_relative_root(&r, ctx);
            append_field(&b, r.p ? r.p : "", width, left);
            free(r.p);
            break;
        }
        case 'H':
            append_field(&b, ctx->root_disp ? ctx->root_disp : ".", width, left);
            break;
        case 's':
            snprintf(num, sizeof(num), "%llu",
                     st ? (unsigned long long)st->stx_size : 0ULL);
            append_field(&b, num, width, left);
            break;
        case 'y': {
            char t[2] = { kind_char(ctx->kind), 0 };
            append_field(&b, t, width, left);
            break;
        }
        case 'Y': {
            char t[2];
            if (ctx->kind == KIND_SYMLINK)
                t[0] = (target_ok && tst) ? mode_find_char(tst->stx_mode) : 'N';
            else
                t[0] = kind_char(ctx->kind);
            t[1] = 0;
            append_field(&b, t, width, left);
            break;
        }
        case 'm':
            snprintf(num, sizeof(num), "%o", st ? (st->stx_mode & 07777u) : 0u);
            append_field(&b, num, width, left);
            break;
        case 'M': {
            char ms[11];
            mode_string(st ? st->stx_mode : 0, ms);
            append_field(&b, ms, width, left);
            break;
        }
        case 'u': {
            struct fbuf ub = {0};
            append_user(&ub, st ? st->stx_uid : 0);
            append_field(&b, ub.p ? ub.p : "0", width, left);
            free(ub.p);
            break;
        }
        case 'g': {
            struct fbuf gb = {0};
            append_group(&gb, st ? st->stx_gid : 0);
            append_field(&b, gb.p ? gb.p : "0", width, left);
            free(gb.p);
            break;
        }
        case 'U':
            snprintf(num, sizeof(num), "%u", st ? st->stx_uid : 0u);
            append_field(&b, num, width, left);
            break;
        case 'G':
            snprintf(num, sizeof(num), "%u", st ? st->stx_gid : 0u);
            append_field(&b, num, width, left);
            break;
        case 'i':
            snprintf(num, sizeof(num), "%llu",
                     st ? (unsigned long long)st->stx_ino : 0ULL);
            append_field(&b, num, width, left);
            break;
        case 'n':
            snprintf(num, sizeof(num), "%llu",
                     st ? (unsigned long long)st->stx_nlink : 0ULL);
            append_field(&b, num, width, left);
            break;
        case 'd':
            snprintf(num, sizeof(num), "%u", ctx->depth);
            append_field(&b, num, width, left);
            break;
        case 'b':
            snprintf(num, sizeof(num), "%llu",
                     st ? (unsigned long long)st->stx_blocks : 0ULL);
            append_field(&b, num, width, left);
            break;
        case 'k':
            snprintf(num, sizeof(num), "%llu",
                     st ? (unsigned long long)((st->stx_blocks + 1) / 2) : 0ULL);
            append_field(&b, num, width, left);
            break;
        case 'l': {
            struct fbuf lb = {0};
            append_symlink_target(&lb, ctx);
            append_field(&b, lb.p ? lb.p : "", width, left);
            free(lb.p);
            break;
        }
        case 't': {
            if (st) {
                time_t t = (time_t)st->stx_mtime.tv_sec;
                char tb[64];
                struct tm tm;
                localtime_r(&t, &tm);
                strftime(tb, sizeof(tb), "%a %b %e %H:%M:%S %Y", &tm);
                append_field(&b, tb, width, left);
            }
            break;
        }
        case 'T':
        case 'A':
        case 'C': {
            if (!*f) break;
            char fc = *f++;
            if (!st) break;
            int64_t sec;
            long nsec;
            if (c == 'T') { sec = (int64_t)st->stx_mtime.tv_sec; nsec = st->stx_mtime.tv_nsec; }
            else if (c == 'A') { sec = (int64_t)st->stx_atime.tv_sec; nsec = st->stx_atime.tv_nsec; }
            else { sec = (int64_t)st->stx_ctime.tv_sec; nsec = st->stx_ctime.tv_nsec; }
            if (fc == '@') {
                snprintf(num, sizeof(num), "%lld.%09ld",
                         (long long)sec, nsec);
                append_field(&b, num, width, left);
            } else if (fc == '+') {
                time_t t = (time_t)sec;
                struct tm tm;
                char tb[64];
                localtime_r(&t, &tm);
                strftime(tb, sizeof(tb), "%Y-%m-%d+%H:%M:%S", &tm);
                append_field(&b, tb, width, left);
            } else {
                char f2[3] = { '%', fc, '\0' };
                time_t t = (time_t)sec;
                struct tm tm;
                char tb[128];
                localtime_r(&t, &tm);
                if (strftime(tb, sizeof(tb), f2, &tm) > 0)
                    append_field(&b, tb, width, left);
            }
            break;
        }
        default:
            fb_putc(&b, '%');
            fb_putc(&b, c);
            break;
        }
    }
done:
    if (b.n > 0)
        emit_action_bytes(ctx, b.p ? b.p : "", b.n);
    free(b.p);
}

static void format_ls(struct eval_ctx *ctx) {
    struct fbuf b = {0};
    struct statx *st = eval_get_stat(ctx);
    char ms[11];
    mode_string(st ? st->stx_mode : 0, ms);
    char date[64] = "?";
    if (st) {
        time_t t = (time_t)st->stx_mtime.tv_sec;
        struct tm tm;
        localtime_r(&t, &tm);
        time_t now = time(NULL);
        if (llabs((long long)now - (long long)t) > 180 * 86400LL)
            strftime(date, sizeof(date), "%b %e  %Y", &tm);
        else
            strftime(date, sizeof(date), "%b %e %H:%M", &tm);
    }
    fb_printf(&b, "%9llu %6llu %s %3llu ",
              st ? (unsigned long long)st->stx_ino : 0ULL,
              st ? (unsigned long long)(st->stx_blocks / 2) : 0ULL,
              ms,
              st ? (unsigned long long)st->stx_nlink : 0ULL);
    struct fbuf uname = {0}, gname = {0};
    append_user(&uname, st ? st->stx_uid : 0);
    append_group(&gname, st ? st->stx_gid : 0);
    append_field(&b, uname.p ? uname.p : "0", 8, true);
    fb_putc(&b, ' ');
    append_field(&b, gname.p ? gname.p : "0", 8, true);
    free(uname.p);
    free(gname.p);
    fb_printf(&b, " %8llu %s %s",
              st ? (unsigned long long)st->stx_size : 0ULL,
              date, ctx->path);
    if (ctx->kind == KIND_SYMLINK) {
        fb_puts(&b, " -> ");
        append_symlink_target(&b, ctx);
    }
    fb_putc(&b, '\n');
    if (ctx->emit_raw && b.n > 0)
        ctx->emit_raw(ctx, b.p ? b.p : "", b.n);
    free(b.p);
}

static int cmp_u64(enum cmp_op cmp, uint64_t lhs, uint64_t rhs) {
    switch (cmp) {
    case CMP_EQ: return lhs == rhs;
    case CMP_GT: return lhs > rhs;
    case CMP_LT: return lhs < rhs;
    case CMP_LE: return lhs <= rhs;
    case CMP_GE: return lhs >= rhs;
    }
    return 0;
}

static bool timespec_satisfies(enum cmp_op cmp, int64_t s1, long n1,
                               int64_t s2, long n2) {
    int c = 0;
    if (s1 < s2) c = -1;
    else if (s1 > s2) c = 1;
    else if (n1 < n2) c = -1;
    else if (n1 > n2) c = 1;
    switch (cmp) {
    case CMP_EQ: return c == 0;
    case CMP_GT: return c > 0;
    case CMP_LT: return c < 0;
    case CMP_LE: return c <= 0;
    case CMP_GE: return c >= 0;
    }
    return false;
}

static bool match_fixed(const struct eval_ctx *ctx, const struct pred *p) {
    bool path = (p->kind == PRED_FIXED_PATH);
    const char *s = path ? ctx->path : ctx->name;
    size_t slen = path ? ctx->path_len : ctx->name_len;
    const char *needle = p->u.fixed.lit;
    size_t nlen = p->u.fixed.len;
    if (nlen == 0)
        return true;
    if (nlen > slen)
        return false;
    bool ci = p->u.fixed.ci;
    if (!ci)
        return fnd_contains(s, slen, needle, nlen);
    return fnd_contains_ci(s, slen, needle, nlen);
}

static bool match_ext_set(const struct eval_ctx *ctx, const struct pred *p) {
    const char *name = ctx->name;
    size_t len = ctx->name_len;
    const char *dot = NULL;
    for (size_t i = len; i > 0; i--) {
        if (name[i - 1] == '.') {
            dot = name + i - 1;
            break;
        }
    }
    if (!dot || dot == name)
        return false;
    const char *ext = dot + 1;
    size_t elen = len - (size_t)(ext - name);
    for (size_t k = 0; k < p->u.exts.n; k++) {
        const char *want = p->u.exts.exts[k];
        size_t wlen = strlen(want);
        if (wlen != elen)
            continue;
        bool ok = p->u.exts.ci ? fnd_eq_ci(ext, want, elen)
                               : memcmp(ext, want, elen) == 0;
        if (ok)
            return true;
    }
    return false;
}

static bool pred_eval(const struct pred *p, struct eval_ctx *ctx) {
    switch (p->kind) {
    case PRED_TRUE: return true;
    case PRED_FALSE: return false;
    case PRED_GLOB_BASENAME:
        return glob_match_n(&p->u.glob, ctx->name, ctx->name_len);
    case PRED_GLOB_PATH:
        return glob_match_n(&p->u.glob, ctx->path, ctx->path_len);
    case PRED_FIXED_BASENAME:
    case PRED_FIXED_PATH:
        return match_fixed(ctx, p);
    case PRED_REGEX_BASENAME:
        return regex_match(&p->u.rx, ctx->rx, ctx->name, ctx->name_len);
    case PRED_REGEX_PATH:
        return regex_match(&p->u.rx, ctx->rx, ctx->path, ctx->path_len);
    case PRED_EXT_SET:
        return match_ext_set(ctx, p);
    case PRED_TYPE: {
        const struct pred *pp = p;
        if (pp->u.type.want_exec) {
            struct statx *st = eval_get_stat(ctx);
            if (!st)
                return false;
            if (ctx->kind != KIND_FILE)
                return false;
            if ((st->stx_mode & 0111) == 0)
                return false;
            if (pp->u.type.kind_mask &&
                !(pp->u.type.kind_mask & KIND_BIT(ctx->kind)))
                return false;
            return true;
        }
        if (pp->u.type.want_empty) {
            if (pp->u.type.kind_mask &&
                !(pp->u.type.kind_mask & KIND_BIT(ctx->kind)))
                return false;
            return eval_is_empty(ctx, ctx->kind);
        }
        return (pp->u.type.kind_mask & KIND_BIT(ctx->kind)) != 0;
    }
    case PRED_SIZE: {
        /* Keep this outside the inner block: `target_used` may point here
           after the block ends and is read below. */
        struct statx tstx;
        const struct statx *target_used = NULL;
        if (p->u.size.files_only) {
            if (ctx->kind != KIND_FILE && ctx->kind != KIND_SYMLINK)
                return false;
            if (ctx->kind == KIND_SYMLINK) {
                if (ctx->dirfd >= 0 && ctx->stat_name) {
                    const struct statx *tst = NULL;
                    if (ctx->target_valid) {
                        tst = ctx->target_stx;
                    } else if (!ctx->target_failed) {
                        if (ctx->stats)
                            ctx->stats->statx_sync++;
                        if (statx(ctx->dirfd, ctx->stat_name, 0,
                                  STATX_BASIC_STATS, &tstx) == 0)
                            tst = &tstx;
                    }
                    if (!tst || S_ISDIR(tst->stx_mode))
                        return false;
                    target_used = tst;
                } else {
                    return false;
                }
            }
        }
        struct statx *owned_st = target_used ? NULL : eval_get_stat(ctx);
        const struct statx *st = target_used ? target_used : owned_st;
        if (!st)
            return false;
        uint64_t unit = p->u.size.unit ? p->u.size.unit : 1;
        uint64_t sz = (uint64_t)st->stx_size;
        if (p->u.size.find_round) {
            uint64_t units = sz == 0 ? 0 : (sz + unit - 1) / unit;
            return cmp_satisfied(p->u.size.cmp, (int64_t)units, (int64_t)p->u.size.n);
        }
        __uint128_t threshold = (__uint128_t)p->u.size.n * unit;
        switch (p->u.size.cmp) {
        case CMP_EQ: return sz == threshold;
        case CMP_GT: return (__uint128_t)sz > threshold;
        case CMP_LT: return (__uint128_t)sz < threshold;
        case CMP_LE: return (__uint128_t)sz <= threshold;
        case CMP_GE: return (__uint128_t)sz >= threshold;
        }
        return false;
    }
    case PRED_AGE: {
        struct statx *st = eval_get_stat(ctx);
        if (!st)
            return false;
        int64_t mtime = (int64_t)st->stx_mtime.tv_sec;
        int64_t age = (int64_t)ctx->now_sec - mtime;
        if (age < 0)
            age = 0;
        int64_t val = age;
        if (p->u.age.floor_div)
            val = age / (int64_t)p->u.age.unit_sec;
        return cmp_satisfied(p->u.age.cmp, val, p->u.age.value);
    }
    case PRED_PERM: {
        struct statx *st = eval_get_stat(ctx);
        if (!st)
            return false;
        uint32_t actual = st->stx_mode & 07777;
        uint32_t want = p->u.perm.mode;
        switch (p->u.perm.op) {
        case PERM_EXACT: return actual == want;
        case PERM_ALL: return (actual & want) == want;
        case PERM_ANY: return (actual & want) != 0;
        }
        return false;
    }
    case PRED_EMPTY: {
        return eval_is_empty(ctx, ctx->kind);
    }
    case PRED_OWNER: {
        struct statx *st = eval_get_stat(ctx);
        if (!st)
            return false;
        if (p->u.owner.uid_ok) {
            bool eq = st->stx_uid == p->u.owner.uid;
            if (p->u.owner.uid_neg) eq = !eq;
            if (!eq) return false;
        }
        if (p->u.owner.gid_ok) {
            bool eq = st->stx_gid == p->u.owner.gid;
            if (p->u.owner.gid_neg) eq = !eq;
            if (!eq) return false;
        }
        return true;
    }
    case PRED_TIME_CMP: {
        struct statx *st = eval_get_stat(ctx);
        if (!st)
            return false;
        struct statx_timestamp ts = st->stx_mtime;
        if (p->u.timecmp.field == 1)
            ts = st->stx_atime;
        else if (p->u.timecmp.field == 2)
            ts = st->stx_ctime;
        return timespec_satisfies(p->u.timecmp.cmp,
                                  (int64_t)ts.tv_sec, (long)ts.tv_nsec,
                                  p->u.timecmp.sec, p->u.timecmp.nsec);
    }
    case PRED_LINKS: {
        struct statx *st = eval_get_stat(ctx);
        return st && cmp_u64(p->u.num.cmp, (uint64_t)st->stx_nlink, p->u.num.n);
    }
    case PRED_INUM: {
        struct statx *st = eval_get_stat(ctx);
        return st && cmp_u64(p->u.num.cmp, (uint64_t)st->stx_ino, p->u.num.n);
    }
    case PRED_SAMEFILE: {
        struct statx *st = eval_get_stat(ctx);
        if (!st)
            return false;
        uint64_t dev = (uint64_t)makedev(st->stx_dev_major, st->stx_dev_minor);
        return dev == p->u.samefile.dev && (uint64_t)st->stx_ino == p->u.samefile.ino;
    }
    case PRED_PRUNE:
        if (!ctx->opt || !ctx->opt->depth_first)
            ctx->prune_requested = true;
        return true;
    case PRED_PRINT:
        if (ctx->emit_raw)
            ctx->emit_raw(ctx, ctx->path, ctx->path_len);
        if (ctx->emit_raw)
            ctx->emit_raw(ctx, "\n", 1);
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    case PRED_PRINT0:
        if (ctx->emit_raw)
            ctx->emit_raw(ctx, ctx->path, ctx->path_len);
        if (ctx->emit_raw) {
            char z = '\0';
            ctx->emit_raw(ctx, &z, 1);
        }
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    case PRED_PRINTF:
        format_printf(ctx, p->u.fmt);
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    case PRED_FPRINT:
        emit_fprint_entry(ctx, p->u.fout.path, '\n');
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    case PRED_FPRINT0:
        emit_fprint_entry(ctx, p->u.fout.path, '\0');
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    case PRED_FPRINTF: {
        const char *old = ctx->file_target;
        ctx->file_target = p->u.fout.path;
        format_printf(ctx, p->u.fout.fmt ? p->u.fout.fmt : "");
        ctx->file_target = old;
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    }
    case PRED_LS:
        format_ls(ctx);
        if (ctx->stats)
            ctx->stats->outputs++;
        return true;
    case PRED_DELETE: {
        int rc = ctx->delete_entry ? ctx->delete_entry(ctx) : -1;
        return rc == 0;
    }
    case PRED_QUIT:
        if (ctx->request_quit)
            ctx->request_quit(ctx);
        return true;
    case PRED_EXEC: {
        int rc = ctx->run_exec ? ctx->run_exec(ctx, p->u.exec) : -1;
        return rc == 0;
    }
    }
    return false;
}

bool expr_eval(const struct expr *e, struct eval_ctx *ctx) {
    if (!e)
        return true;
    switch (e->type) {
    case EXPR_PRED:
        return pred_eval(e->pred, ctx);
    case EXPR_NOT:
        return !expr_eval(e->kids[0], ctx);
    case EXPR_AND:
        for (size_t i = 0; i < e->nkids; i++) {
            if (!expr_eval(e->kids[i], ctx))
                return false;
        }
        return true;
    case EXPR_OR:
        for (size_t i = 0; i < e->nkids; i++) {
            if (expr_eval(e->kids[i], ctx))
                return true;
        }
        return false;
    }
    return false;
}

void exclude_list_add(struct exclude_list *el, const char *pattern) {
    if (!el || !pattern)
        return;
    el->items = xrealloc(el->items, (el->n + 1) * sizeof(*el->items));
    struct exclude_pat *ep = &el->items[el->n++];
    memset(ep, 0, sizeof(*ep));
    ep->has_slash = strchr(pattern, '/') != NULL;
    const char *pat = pattern;
    if (pat[0] == '.' && pat[1] == '/')
        pat += 2;
    glob_init(&ep->glob, pat, false, ep->has_slash);
}

bool exclude_list_match(const struct exclude_list *el, const char *path,
                        const char *name) {
    if (!el || el->n == 0)
        return false;
    const char *p = path;
    if (p[0] == '.' && p[1] == '/')
        p += 2;
    for (size_t i = 0; i < el->n; i++) {
        const struct exclude_pat *ep = &el->items[i];
        if (ep->has_slash) {
            if (glob_match(&ep->glob, p))
                return true;
        } else {
            if (glob_match(&ep->glob, name))
                return true;
            if (glob_match(&ep->glob, p))
                return true;
        }
    }
    return false;
}

void exclude_list_free(struct exclude_list *el) {
    if (!el)
        return;
    for (size_t i = 0; i < el->n; i++)
        glob_free(&el->items[i].glob);
    free(el->items);
    free(el);
}
