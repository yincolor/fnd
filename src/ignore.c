#include "ignore.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include "plat/fs.h"

struct rule_vec {
    struct ignore_rule *rules;
    size_t n;
    size_t cap;
};

static void rule_vec_push(struct rule_vec *v, struct ignore_rule r) {
    if (v->n == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 8;
        v->rules = xrealloc(v->rules, v->cap * sizeof(*v->rules));
    }
    v->rules[v->n++] = r;
}

static void rule_vec_free(struct rule_vec *v) {
    for (size_t i = 0; i < v->n; i++)
        glob_free(&v->rules[i].glob);
    fnd_free(v->rules);
    memset(v, 0, sizeof(*v));
}

static char *read_all_fd(fnd_handle fd, size_t *out_len) {
    size_t cap = 4096;
    size_t len = 0;
    char *buf = xmalloc(cap + 1);
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            buf = xrealloc(buf, cap + 1);
        }
        long n = fnd_file_read(fd, buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fnd_free(buf);
            return NULL;
        }
        if (n == 0)
            break;
        len += (size_t)n;
    }
    buf[len] = '\0';
    *out_len = len;
    return buf;
}

static void add_pattern(struct rule_vec *v, const char *raw, size_t rawlen,
                        bool is_git) {
    /* Work on a mutable copy. */
    char *line = xstrndup(raw, rawlen);
    size_t len = strlen(line);

    /* Strip trailing CR. */
    if (len > 0 && line[len - 1] == '\r')
        line[--len] = '\0';

    /* Trim unescaped trailing spaces. */
    while (len > 0 && line[len - 1] == ' ') {
        size_t bs = 0;
        size_t j = len - 1;
        while (j > 0 && line[j - 1] == '\\') {
            bs++;
            j--;
        }
        if (bs % 2 == 1)
            break;
        line[--len] = '\0';
    }

    if (len == 0 || line[0] == '#') {
        fnd_free(line);
        return;
    }

    bool negated = false;
    char *p = line;
    if (*p == '!') {
        negated = true;
        p++;
    } else if (*p == '\\' && (p[1] == '#' || p[1] == '!')) {
        p++;
    }
    if (!*p) {
        fnd_free(line);
        return;
    }

    bool dir_only = false;
    size_t plen = strlen(p);
    if (plen > 0 && p[plen - 1] == '/') {
        dir_only = true;
        p[--plen] = '\0';
    }
    if (plen == 0) {
        fnd_free(line);
        return;
    }

    bool anchored = false;
    if (*p == '/') {
        anchored = true;
        p++;
        plen--;
    }
    if (plen == 0) {
        fnd_free(line);
        return;
    }

    bool has_slash = strchr(p, '/') != NULL;
    bool match_path = anchored || has_slash;

    struct ignore_rule r;
    memset(&r, 0, sizeof(r));
    r.negated = negated;
    r.dir_only = dir_only;
    r.match_path = match_path;
    r.is_git = is_git;
    r.is_global = false;
    glob_init(&r.glob, p, false, match_path);
    rule_vec_push(v, r);
    fnd_free(line);
}

static void parse_ignore_buffer(struct rule_vec *v, const char *buf, size_t len,
                                bool is_git) {
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n')
            pos++;
        add_pattern(v, buf + start, pos - start, is_git);
        if (pos < len && buf[pos] == '\n')
            pos++;
    }
}

static void load_file_path(struct rule_vec *v, const char *path, bool is_git) {
    if (!path || !*path)
        return;
    fnd_handle fd = fnd_file_open(path, FND_OPEN_RDONLY, 0);
    if (!fnd_handle_valid(fd))
        return;
    size_t len = 0;
    char *buf = read_all_fd(fd, &len);
    fnd_handle_close(fd);
    if (!buf)
        return;
    parse_ignore_buffer(v, buf, len, is_git);
    fnd_free(buf);
}

static void load_file_abs(struct rule_vec *v, const char *base, const char *name,
                          bool is_git) {
    char *path = path_join(base, name);
    load_file_path(v, path, is_git);
    fnd_free(path);
}

static const char *home_dir_env(void) {
    const char *home = getenv("HOME");
#ifdef _WIN32
    if (!home || !*home)
        home = getenv("USERPROFILE");
#endif
    return home;
}

static char *expand_tilde(const char *p) {
    if (!p || p[0] != '~')
        return p ? xstrdup(p) : NULL;
    const char *home = home_dir_env();
    if (!home)
        return xstrdup(p);
    if (p[1] == '\0')
        return xstrdup(home);
    if (p[1] == '/') {
        char *out = xmalloc(strlen(home) + strlen(p + 1) + 1);
        sprintf(out, "%s%s", home, p + 1);
        return out;
    }
    return xstrdup(p);
}

static char *trim_inplace(char *s) {
    while (*s == ' ' || *s == '\t')
        s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
    return s;
}

/* Parse a simple git config file for core.excludesFile. */
static void parse_git_config_file(const char *path, char **out_path) {
    fnd_handle fd = fnd_file_open(path, FND_OPEN_RDONLY, 0);
    if (!fnd_handle_valid(fd))
        return;
    size_t len = 0;
    char *buf = read_all_fd(fd, &len);
    fnd_handle_close(fd);
    if (!buf)
        return;
    bool in_core = false;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *t = trim_inplace(line);
        if (!*t || *t == '#' || *t == ';')
            continue;
        if (*t == '[') {
            char *end = strchr(t, ']');
            if (end)
                *end = '\0';
            char *sec = trim_inplace(t + 1);
            in_core = (fnd_strcasecmp(sec, "core") == 0);
            continue;
        }
        if (!in_core)
            continue;
        char *eq = strchr(t, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = trim_inplace(t);
        char *val = trim_inplace(eq + 1);
        if (fnd_strcasecmp(key, "excludesFile") != 0)
            continue;
        size_t vl = strlen(val);
        if (vl >= 2 && ((val[0] == '"' && val[vl - 1] == '"') ||
                        (val[0] == '\'' && val[vl - 1] == '\''))) {
            val[vl - 1] = '\0';
            val++;
        }
        fnd_free(*out_path);
        *out_path = expand_tilde(val);
    }
    fnd_free(buf);
}

static char *find_global_git_ignore(void) {
    char *configured = NULL;
    const char *gitcfg = getenv("GIT_CONFIG_GLOBAL");
    if (gitcfg && *gitcfg) {
        parse_git_config_file(gitcfg, &configured);
    } else {
        const char *home = home_dir_env();
        const char *xdg = getenv("XDG_CONFIG_HOME");
        if (xdg && *xdg) {
            char *p = path_join(xdg, "git/config");
            parse_git_config_file(p, &configured);
            fnd_free(p);
        }
        if (home && *home) {
            char *p = path_join(home, ".gitconfig");
            parse_git_config_file(p, &configured);
            fnd_free(p);
        }
    }
    if (configured)
        return configured;
    const char *home = home_dir_env();
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg)
        return path_join(xdg, "git/ignore");
    if (home && *home)
        return path_join(home, ".config/git/ignore");
    return NULL;
}

static struct ignore_set *set_new(struct ignore_set *parent, const char *base,
                                  struct rule_vec *v) {
    struct ignore_set *s = xcalloc(1, sizeof(*s));
    s->parent = parent; /* takes ownership of one reference */
    atomic_init(&s->refcount, 1);
    s->base = xstrdup(base);
    s->rules = v->rules;
    s->nrules = v->n;
    v->rules = NULL;
    v->n = v->cap = 0;
    return s;
}

struct ignore_set *ignore_set_ref(struct ignore_set *s) {
    if (s)
        atomic_fetch_add_explicit(&s->refcount, 1, memory_order_relaxed);
    return s;
}

void ignore_set_unref(struct ignore_set *s) {
    while (s) {
        int old = atomic_fetch_sub_explicit(&s->refcount, 1, memory_order_acq_rel);
        if (old > 1)
            break;
        struct ignore_set *parent = s->parent;
        for (size_t i = 0; i < s->nrules; i++)
            glob_free(&s->rules[i].glob);
        fnd_free(s->rules);
        fnd_free(s->base);
        fnd_free(s);
        s = parent;
    }
}

static bool path_has_dotgit(const char *base) {
    char *p = path_join(base, ".git");
    struct fnd_stat st;
    bool ok = fnd_stat_at(FND_AT_FDCWD, p, FND_STAT_NOFOLLOW, &st) == 0;
    fnd_free(p);
    return ok;
}

/* Is `base` inside (or equal to) a git repository? Walk upwards. */
static bool detect_git_ancestors(const char *base, char ***ancestors_out,
                                 size_t *nanc_out) {
    /* Collect ancestor paths from base's parent up to "/". */
    size_t cap = 16, n = 0;
    char **anc = xmalloc(cap * sizeof(char *));
    char *cur = xstrdup(base);
    bool in_git = path_has_dotgit(cur);
    while (!path_is_root(cur)) {
        char *slash = strrchr(cur, '/');
        if (!slash)
            break;
        if (slash == cur)
            cur[1] = '\0';
        else if (slash == cur + 2 && cur[1] == ':')
            slash[1] = '\0';
        else
            *slash = '\0';
        if (n == cap) {
            cap *= 2;
            anc = xrealloc(anc, cap * sizeof(char *));
        }
        anc[n++] = xstrdup(cur);
        if (path_has_dotgit(cur))
            in_git = true;
        if (path_is_root(cur))
            break;
    }
    fnd_free(cur);
    *ancestors_out = anc;
    *nanc_out = n; /* deepest first */
    return in_git;
}

struct ignore_set *ignore_set_prepare_root(const char *root_abs,
                                           const struct ignore_config *cfg,
                                           bool *in_git_repo) {
    char **anc = NULL;
    size_t nanc = 0;
    bool in_git = detect_git_ancestors(root_abs, &anc, &nanc);
    *in_git_repo = in_git;

    /* Lowest precedence: global git ignore + custom --ignore-file entries.
       They are applied relative to the search root. */
    struct ignore_set *chain = NULL;
    struct rule_vec low = {0};
    if (cfg->global_ignore && (!cfg->require_git || in_git)) {
        char *global = find_global_git_ignore();
        if (global) {
            size_t before = low.n;
            load_file_path(&low, global, true);
            for (size_t i = before; i < low.n; i++)
                low.rules[i].is_global = true;
            fnd_free(global);
        }
    }
    for (size_t i = 0; i < cfg->n_ignore_files; i++) {
        char *p = expand_tilde(cfg->ignore_files[i]);
        if (p) {
            load_file_path(&low, p, false);
            fnd_free(p);
        }
    }
    if (low.n > 0)
        chain = set_new(NULL, root_abs, &low);
    else
        rule_vec_free(&low);

    if (cfg->ignore_parent) {
        /* anc[] is deepest-first. Build chain from shallowest to deepest. */
        bool repo_found = false;
        for (size_t idx = nanc; idx > 0; idx--) {
            const char *base = anc[idx - 1];
            bool has_dotgit = path_has_dotgit(base);
            if (has_dotgit)
                repo_found = true;
            struct rule_vec v = {0};
            if (!cfg->require_git || repo_found) {
                /* .git/info/exclude if this directory is a repo root */
                load_file_abs(&v, base, ".git/info/exclude", true);
                load_file_abs(&v, base, ".gitignore", true);
            }
            load_file_abs(&v, base, ".ignore", false);
            load_file_abs(&v, base, ".fdignore", false);
            bool boundary = cfg->require_git && has_dotgit;
            if (v.n > 0 || boundary) {
                struct ignore_set *s = set_new(chain, base, &v);
                s->repo_boundary = boundary;
                chain = s;
            } else {
                rule_vec_free(&v);
            }
        }
    }
    for (size_t i = 0; i < nanc; i++)
        fnd_free(anc[i]);
    fnd_free(anc);
    return chain;
}

struct ignore_set *ignore_set_enter_mask(struct ignore_set *parent,
                                         const char *dir_abs, fnd_handle dirfd,
                                         bool *in_git_repo,
                                         const struct ignore_config *cfg,
                                         unsigned present_mask) {
    fnd_handle fd_gitignore = (present_mask & IGN_PRESENT_GITIGNORE)
        ? fnd_file_open_at(dirfd, ".gitignore", FND_OPEN_RDONLY, 0)
        : FND_INVALID_HANDLE;
    fnd_handle fd_ignore = (present_mask & IGN_PRESENT_IGNORE)
        ? fnd_file_open_at(dirfd, ".ignore", FND_OPEN_RDONLY, 0)
        : FND_INVALID_HANDLE;
    fnd_handle fd_fdignore = (present_mask & IGN_PRESENT_FDIGNORE)
        ? fnd_file_open_at(dirfd, ".fdignore", FND_OPEN_RDONLY, 0)
        : FND_INVALID_HANDLE;

    bool has_git_dir = false;
    /* Check for .git when it could matter. A complete directory scan that did
       not contain .git can skip the fstatat entirely. */
    bool probe_git = false;
    if (present_mask & IGN_PRESENT_GIT)
        probe_git = true;
    if (probe_git) {
        struct fnd_stat st;
        if (fnd_stat_at(dirfd, ".git", FND_STAT_NOFOLLOW, &st) == 0)
            has_git_dir = true;
    }
    if (has_git_dir)
        *in_git_repo = true;

    struct rule_vec v = {0};
    bool allow_git = !cfg->require_git || *in_git_repo;

    if (has_git_dir) {
        fnd_handle fd = fnd_file_open_at(dirfd, ".git/info/exclude",
                                         FND_OPEN_RDONLY, 0);
        if (fnd_handle_valid(fd)) {
            size_t len = 0;
            char *buf = read_all_fd(fd, &len);
            fnd_handle_close(fd);
            if (buf) {
                parse_ignore_buffer(&v, buf, len, true);
                fnd_free(buf);
            }
        }
    }
    if (allow_git && fnd_handle_valid(fd_gitignore)) {
        size_t len = 0;
        char *buf = read_all_fd(fd_gitignore, &len);
        if (buf) {
            parse_ignore_buffer(&v, buf, len, true);
            fnd_free(buf);
        }
    }
    if (fnd_handle_valid(fd_ignore)) {
        size_t len = 0;
        char *buf = read_all_fd(fd_ignore, &len);
        if (buf) {
            parse_ignore_buffer(&v, buf, len, false);
            fnd_free(buf);
        }
    }
    if (fnd_handle_valid(fd_fdignore)) {
        size_t len = 0;
        char *buf = read_all_fd(fd_fdignore, &len);
        if (buf) {
            parse_ignore_buffer(&v, buf, len, false);
            fnd_free(buf);
        }
    }
    if (fnd_handle_valid(fd_gitignore))
        fnd_handle_close(fd_gitignore);
    if (fnd_handle_valid(fd_ignore))
        fnd_handle_close(fd_ignore);
    if (fnd_handle_valid(fd_fdignore))
        fnd_handle_close(fd_fdignore);

    bool boundary = cfg->require_git && has_git_dir;
    if (v.n == 0 && !boundary) {
        rule_vec_free(&v);
        return ignore_set_ref(parent);
    }
    struct ignore_set *ns = set_new(ignore_set_ref(parent), dir_abs, &v);
    ns->repo_boundary = boundary;
    return ns;
}

struct ignore_set *ignore_set_enter(struct ignore_set *parent,
                                    const char *dir_abs, fnd_handle dirfd,
                                    bool *in_git_repo,
                                    const struct ignore_config *cfg) {
    return ignore_set_enter_mask(parent, dir_abs, dirfd, in_git_repo, cfg,
                                 IGN_PRESENT_ALL);
}

bool ignore_is_ignored(const struct ignore_set *set, const char *fs_path,
                       const char *name, bool is_dir) {
    if (!set)
        return false;
    size_t flen = strlen(fs_path);
    bool skip_outer_git = false;
    for (const struct ignore_set *s = set; s; s = s->parent) {
        const char *rel = NULL;
        size_t blen = strlen(s->base);
        if (blen > 0 && s->base[blen - 1] == '/') {
            if (flen >= blen && strncmp(fs_path, s->base, blen) == 0)
                rel = fs_path + blen;
            else
                continue;
        } else if (flen > blen && strncmp(fs_path, s->base, blen) == 0 &&
                   fs_path[blen] == '/') {
            rel = fs_path + blen + 1;
        } else if (flen == blen && strncmp(fs_path, s->base, blen) == 0) {
            rel = "";
        } else {
            continue;
        }
        size_t rlen = strlen(rel);
        for (size_t i = s->nrules; i > 0; i--) {
            const struct ignore_rule *r = &s->rules[i - 1];
            if (skip_outer_git && r->is_git && !r->is_global)
                continue;
            if (r->dir_only && !is_dir)
                continue;
            if (r->match_path) {
                if (glob_match_n(&r->glob, rel, rlen))
                    return !r->negated;
            } else {
                if (glob_match(&r->glob, name))
                    return !r->negated;
            }
        }
        if (s->repo_boundary)
            skip_outer_git = true;
    }
    return false;
}
