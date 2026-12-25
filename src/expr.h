#ifndef FND_EXPR_H
#define FND_EXPR_H

#include "fnd.h"
#include "glob.h"
#include "regex.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "plat/thread.h"
#include "plat/fs.h"

enum cmp_op {
    CMP_EQ = 0,
    CMP_GT,
    CMP_LT,
    CMP_LE,
    CMP_GE
};

enum pred_kind {
    PRED_TRUE = 0,
    PRED_FALSE,
    PRED_GLOB_BASENAME,
    PRED_GLOB_PATH,
    PRED_FIXED_BASENAME,
    PRED_FIXED_PATH,
    PRED_REGEX_BASENAME,
    PRED_REGEX_PATH,
    PRED_EXT_SET,
    PRED_TYPE,
    PRED_SIZE,
    PRED_AGE,
    PRED_PERM,
    PRED_EMPTY,
    PRED_OWNER,
    PRED_TIME_CMP,
    PRED_LINKS,
    PRED_INUM,
    PRED_SAMEFILE,
    PRED_PRUNE,
    PRED_PRINT,
    PRED_PRINT0,
    PRED_DELETE,
    PRED_QUIT,
    PRED_PRINTF,
    PRED_FPRINT,
    PRED_FPRINT0,
    PRED_FPRINTF,
    PRED_LS,
    PRED_EXEC
};

struct exec_spec {
    char **argv;
    size_t argc;
    bool batch;
    bool execdir;
    bool has_placeholder;
    bool append_if_missing;
    fnd_mutex_t lock;
    char **pending;
    char **pending_dirs;
    size_t npending;
    size_t pending_cap;
};

struct pred {
    enum pred_kind kind;
    union {
        struct glob_pat glob;
        struct {
            char *lit;
            size_t len;
            bool ci;
        } fixed;
        struct regex_pat rx;
        struct {
            char **exts;
            size_t n;
            bool ci;
        } exts;
        struct {
            uint32_t kind_mask;
            bool want_exec;
            bool want_empty;
        } type;
        struct {
            enum cmp_op cmp;
            uint64_t n;
            uint64_t unit;
            bool find_round;
            bool files_only;
        } size;
        struct {
            enum cmp_op cmp;
            int64_t value;
            uint64_t unit_sec;
            bool floor_div;
        } age;
        struct {
            enum cmp_op_group { PERM_EXACT = 0, PERM_ALL, PERM_ANY } op;
            uint32_t mode;
        } perm;
        struct {
            bool uid_ok, uid_neg;
            bool gid_ok, gid_neg;
            uint32_t uid, gid;
        } owner;
        struct {
            enum cmp_op cmp;
            int64_t sec;
            long nsec;
            int field; /* 0 mtime, 1 atime, 2 ctime */
        } timecmp;
        struct {
            enum cmp_op cmp;
            uint64_t n;
        } num;
        struct {
            uint64_t dev, ino;
        } samefile;
        char *fmt;
        struct {
            char *path;
            char *fmt;
        } fout;
        struct exec_spec *exec;
    } u;
};

enum expr_type {
    EXPR_PRED = 0,
    EXPR_AND,
    EXPR_OR,
    EXPR_NOT
};

struct expr {
    enum expr_type type;
    struct pred *pred;
    struct expr **kids;
    size_t nkids;
    int cost;
};

struct eval_ctx {
    const struct options *opt;
    const char *name;
    size_t name_len;
    const char *path;
    size_t path_len;
    const char *fs_path;
    size_t fs_path_len;
    uint32_t depth;
    unsigned kind;
    unsigned char d_type;
    fnd_handle dirfd;
    const char *stat_name;
    bool use_path_stat;
    bool follow;
    int stat_flags;
    struct fnd_stat stx_buf;
    struct fnd_stat *stx;
    bool st_valid;
    bool st_failed;
    const struct fnd_stat *target_stx;
    bool target_valid;
    bool target_failed;
    struct regex_thread *rx;
    uint64_t now_sec;
    struct worker_stats *stats;
    /* Action callbacks and context (implemented by traverse.c). */
    void (*emit_raw)(struct eval_ctx *, const char *, size_t);
    void (*emit_file)(struct eval_ctx *, const char *, const char *, size_t);
    const char *file_target;
    void *action_ctx;
    bool prune_requested;
    int (*delete_entry)(struct eval_ctx *);
    int (*run_exec)(struct eval_ctx *, struct exec_spec *);
    void (*request_quit)(struct eval_ctx *);
    const char *root_disp;
    size_t root_disp_len;
};

struct exclude_pat {
    struct glob_pat glob;
    bool has_slash;
};

struct exclude_list {
    struct exclude_pat *items;
    size_t n;
};

/* pred constructors */
struct pred *pred_new(enum pred_kind kind);
struct pred *pred_true(void);
struct pred *pred_false(void);
struct pred *pred_glob(enum pred_kind kind, const char *pattern, bool ci,
                       bool path_mode);
struct pred *pred_fixed(bool path, const char *literal, bool ci);
struct pred *pred_regex(bool path, const char *pattern, bool ci, char **errmsg);
struct pred *pred_type(uint32_t kind_mask, bool want_exec, bool want_empty);
struct pred *pred_size(enum cmp_op cmp, uint64_t n, uint64_t unit, bool find_round);
struct pred *pred_age(enum cmp_op cmp, int64_t value, uint64_t unit_sec, bool floor_div);
struct pred *pred_perm(uint32_t mode, int op);
struct pred *pred_empty(void);
struct pred *pred_owner(bool uid_ok, uint32_t uid, bool uid_neg,
                       bool gid_ok, uint32_t gid, bool gid_neg);
struct pred *pred_time_cmp(enum cmp_op cmp, int64_t sec, long nsec);
struct pred *pred_time_cmp_field(enum cmp_op cmp, int64_t sec, long nsec,
                                 int field);
struct pred *pred_links(enum cmp_op cmp, uint64_t n);
struct pred *pred_inum(enum cmp_op cmp, uint64_t n);
struct pred *pred_samefile(uint64_t dev, uint64_t ino);
struct pred *pred_printf(const char *fmt);
struct pred *pred_fprint(enum pred_kind kind, const char *path, const char *fmt);
struct pred *pred_exec(struct exec_spec *spec);
void pred_free(struct pred *p);

struct exec_spec *exec_spec_new(bool batch, bool execdir, bool append_if_missing,
                                char **argv, size_t argc);
void exec_spec_free(struct exec_spec *s);

/* expression constructors (take ownership of children) */
struct expr *expr_pred(struct pred *p);
struct expr *expr_not(struct expr *child);
struct expr *expr_and(struct expr **kids, size_t n);
struct expr *expr_or(struct expr **kids, size_t n);
void expr_free(struct expr *e);
int expr_cost(const struct expr *e);
bool expr_requires_stat(const struct expr *e);
bool expr_needs_symlink_target(const struct expr *e);
bool expr_eval(const struct expr *e, struct eval_ctx *ctx);

/* Lazy stat helper used by predicates. */
struct fnd_stat *eval_get_stat(struct eval_ctx *ctx);
bool eval_is_empty(struct eval_ctx *ctx, unsigned kind);

/* Excludes (-E) */
void exclude_list_add(struct exclude_list *el, const char *pattern);
bool exclude_list_match(const struct exclude_list *el, const char *path,
                        const char *name);
void exclude_list_free(struct exclude_list *el);

#endif
