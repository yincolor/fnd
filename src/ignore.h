#ifndef FND_IGNORE_H
#define FND_IGNORE_H

#include "fnd.h"
#include "glob.h"
#include "plat/fs.h"
#include <stdbool.h>

struct ignore_config {
    bool require_git;
    bool ignore_parent;
    char **ignore_files;
    size_t n_ignore_files;
    bool global_ignore;
};

struct ignore_rule {
    struct glob_pat glob;
    bool negated;
    bool dir_only;
    bool match_path;   /* match relative path from base (anchored) */
    bool is_git;       /* originated from .gitignore / .git/info/exclude */
    bool is_global;    /* global git ignore (not dropped at nested repo) */
};

struct ignore_set {
    struct ignore_set *parent;
    atomic_int refcount;
    char *base;
    struct ignore_rule *rules;
    size_t nrules;
    bool repo_boundary; /* this directory is a git repository root */
};

/* Build the ancestor ignore chain for a root. */
struct ignore_set *ignore_set_prepare_root(const char *root_abs,
                                           const struct ignore_config *cfg,
                                           bool *in_git_repo);

/* Load ignore files from dir_abs (using dirfd) and chain them onto parent. */
#define IGN_PRESENT_GITIGNORE 1u
#define IGN_PRESENT_IGNORE    2u
#define IGN_PRESENT_FDIGNORE  4u
#define IGN_PRESENT_GIT       8u
#define IGN_PRESENT_ALL       15u

struct ignore_set *ignore_set_enter_mask(struct ignore_set *parent,
                                         const char *dir_abs, fnd_handle dirfd,
                                         bool *in_git_repo,
                                         const struct ignore_config *cfg,
                                         unsigned present_mask);
struct ignore_set *ignore_set_enter(struct ignore_set *parent,
                                    const char *dir_abs, fnd_handle dirfd,
                                    bool *in_git_repo,
                                    const struct ignore_config *cfg);

struct ignore_set *ignore_set_ref(struct ignore_set *s);
void ignore_set_unref(struct ignore_set *s);

bool ignore_is_ignored(const struct ignore_set *set, const char *fs_path,
                       const char *name, bool is_dir);

#endif
