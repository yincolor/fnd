#ifndef FND_H
#define FND_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <sys/stat.h>

#define FND_VERSION "0.4.2"

/* Entry classification shared across modules. */
enum entry_kind {
    KIND_UNKNOWN = 0,
    KIND_FILE,
    KIND_DIR,
    KIND_SYMLINK,
    KIND_SOCKET,
    KIND_PIPE,
    KIND_BLOCK,
    KIND_CHAR,
    KIND_ERROR
};

#define KIND_BIT(k) (1u << (unsigned)(k))

struct expr;
struct exclude_list;
struct ignore_set;
struct exec_spec;

struct options {
    bool find_mode;

    /* Traversal semantics */
    bool show_hidden;
    bool ignore_enabled;
    bool require_git;
    bool ignore_parent;
    bool follow;           /* -L, follow all symlinks */
    bool follow_cmdline;   /* find -H, follow only command line symlinks */
    bool no_follow;        /* find -P */
    uint32_t max_depth;    /* UINT32_MAX = unlimited */
    uint32_t min_depth;

    /* Matching / output */
    bool print0;
    bool absolute_path;
    bool full_path;
    bool quiet;
    bool stats;
    bool print_root;       /* find mode: evaluate the root itself */
    bool prune_matches;    /* fd --prune: skip descending matched dirs */
    bool one_file_system;  /* fd --one-file-system / find -xdev */
    int strip_cwd_prefix;  /* 0 auto, 1 always, 2 never */
    bool strip_cwd_prefix_set;
    char *format;          /* fd --format template */
    bool list_details;     /* fd --list-details */
    int hyperlink_mode;    /* 0 never (default), 1 always, 2 auto */
    bool depth_first;      /* find -depth */
    bool find_has_action;  /* explicit find action suppresses default print */
    uint32_t batch_size;   /* fd --batch-size (0 = unlimited) */
    bool parallel_exec;    /* find --parallel-exec: parallelize batch exec */
    struct exec_spec *fd_exec; /* fd --exec / --exec-batch */
    int threads;           /* 0 = auto (available logical CPUs) */
    int color_mode;        /* 0 auto, 1 always, 2 never */
    int64_t max_results;   /* -1 = unlimited */

    char **ignore_files;
    size_t n_ignore_files;
    bool global_ignore;

    char **roots;
    size_t nroots;
    bool implicit_root;    /* no root given, default "." but suppress "./" prefix */

    struct expr *expr;
    bool expr_needs_stat;
    struct exclude_list *excludes;

    /* Tuning */
    uint32_t shard_chunk;
};

struct worker_stats {
    uint64_t dirs_opened;
    uint64_t getdents_calls;
    uint64_t entries_scanned;
    uint64_t statx_sync;
    uint64_t statx_uring_requests;
    uint64_t statx_uring_batches;
    uint64_t uring_fallbacks;
    uint64_t outputs;
    uint64_t errors;
    uint64_t err_enoent;
    uint64_t err_eacces;
    uint64_t err_eloop;
    uint64_t err_other;
    uint64_t pruned_dirs;
    uint64_t pruned_entries;
    uint64_t ns_scan;
    uint64_t ns_match;
    uint64_t ns_stat;
    uint64_t ns_output;
    uint64_t ns_worker_wall;
    uint64_t ns_idle;
    uint64_t ns_busy;
};

static inline unsigned kind_from_dtype(unsigned char dt) {
    /* Linux DT_* values */
    switch (dt) {
    case 4:  return KIND_DIR;
    case 8:  return KIND_FILE;
    case 10: return KIND_SYMLINK;
    case 12: return KIND_SOCKET;
    case 1:  return KIND_PIPE;
    case 6:  return KIND_BLOCK;
    case 2:  return KIND_CHAR;
    default: return KIND_UNKNOWN;
    }
}

static inline unsigned kind_from_mode(unsigned mode) {
    switch (mode & S_IFMT) {
    case S_IFREG: return KIND_FILE;
    case S_IFDIR: return KIND_DIR;
    case S_IFLNK: return KIND_SYMLINK;
    case S_IFSOCK: return KIND_SOCKET;
    case S_IFIFO: return KIND_PIPE;
    case S_IFBLK: return KIND_BLOCK;
    case S_IFCHR: return KIND_CHAR;
    default: return KIND_UNKNOWN;
    }
}

#endif
