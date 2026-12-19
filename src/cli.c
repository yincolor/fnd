#include "fnd.h"
#include "expr.h"
#include "glob.h"
#include "util.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <grp.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

/* ------------------------------------------------------------------ */
/* Small dynamic string vector                                         */
/* ------------------------------------------------------------------ */
struct str_vec {
    char **v;
    size_t n, cap;
};

static void sv_push(struct str_vec *sv, const char *s) {
    if (sv->n == sv->cap) {
        sv->cap = sv->cap ? sv->cap * 2 : 8;
        sv->v = xrealloc(sv->v, sv->cap * sizeof(char *));
    }
    sv->v[sv->n++] = xstrdup(s);
}

static void sv_free(struct str_vec *sv) {
    for (size_t i = 0; i < sv->n; i++)
        free(sv->v[i]);
    free(sv->v);
    memset(sv, 0, sizeof(*sv));
}

static char *fmt_err(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *buf = NULL;
    if (vasprintf(&buf, fmt, ap) < 0)
        buf = xstrdup("invalid arguments");
    va_end(ap);
    return buf;
}

static bool options_add_ignore_file(struct options *opt, const char *path) {
    opt->ignore_files = xrealloc(opt->ignore_files,
                                 (opt->n_ignore_files + 1) * sizeof(char *));
    opt->ignore_files[opt->n_ignore_files++] = xstrdup(path);
    return true;
}

/* Match "--name" or "--name=value"; val is NULL when no "=value" part. */
static bool long_opt_match(const char *tok, const char *name,
                           const char **val) {
    size_t n = strlen(name);
    if (strncmp(tok, name, n) != 0)
        return false;
    if (tok[n] == '\0') {
        *val = NULL;
        return true;
    }
    if (tok[n] == '=') {
        *val = tok + n + 1;
        return true;
    }
    return false;
}

static bool find_style_option(const char *tok) {
    static const char *const names[] = {
        "-name", "-iname", "-path", "-ipath", "-type", "-maxdepth",
        "-mindepth", "-mtime", "-mmin", "-perm", "-empty", "-not", "-or",
        "-and", "-o", "-true", "-false", "-print", "-print0", "-P", "!",
        "(", ")", "-regex", "-iregex", "-newer", "-newermt", "-quit",
        "-depth", "-xdev", "-mount", "-delete", "-links", "-inum",
        "-samefile", "-prune", "-printf", "-ls", "-fprint", "-fprint0",
        "-fprintf", "-exec", "-execdir", "-files0-from", NULL
    };
    for (size_t i = 0; names[i]; i++) {
        if (strcmp(tok, names[i]) == 0)
            return true;
    }
    if (strncmp(tok, "-newer", 6) == 0 && strlen(tok) == 8)
        return true;
    return false;
}

static bool fd_style_option(const char *tok) {
    static const char *const exact[] = {
        "-g", "-F", "-e", "-E", "-t", "-d", "-i", "-s", "-u", "-I", "-0",
        "-p", "-a", "-S", "-c", "-x", "-X", "-l", "--glob", "--fixed-strings",
        "--extension", "--exclude", "--type", "--max-depth", "--min-depth",
        "--full-path", "--absolute-path", "--ignore-case", "--case-sensitive",
        "--unrestricted", "--print0", "--size", "--exec", "--exec-batch",
        "--list-details", "--strip-cwd-prefix", "--and",
        "--owner", "--changed-within", "--changed-before", "--newer",
        "--older", NULL
    };
    for (size_t i = 0; exact[i]; i++) {
        if (strcmp(tok, exact[i]) == 0)
            return true;
    }
    return strncmp(tok, "--changed-", 10) == 0;
}

/* ------------------------------------------------------------------ */
/* Parsing helpers                                                     */
/* ------------------------------------------------------------------ */
static bool parse_type_list(const char *s, uint32_t *mask, bool *want_exec,
                            bool *want_empty) {
    char *copy = xstrdup(s);
    bool ok = true;
    char *p = copy;
    while (p && *p) {
        char *comma = strchr(p, ',');
        if (comma)
            *comma = '\0';
        if (!*p) {
            ok = false;
            break;
        }
        if (strcmp(p, "f") == 0 || strcmp(p, "file") == 0)
            *mask |= KIND_BIT(KIND_FILE);
        else if (strcmp(p, "d") == 0 || strcmp(p, "dir") == 0 ||
                 strcmp(p, "directory") == 0)
            *mask |= KIND_BIT(KIND_DIR);
        else if (strcmp(p, "l") == 0 || strcmp(p, "symlink") == 0)
            *mask |= KIND_BIT(KIND_SYMLINK);
        else if (strcmp(p, "p") == 0 || strcmp(p, "pipe") == 0 ||
                 strcmp(p, "fifo") == 0)
            *mask |= KIND_BIT(KIND_PIPE);
        else if (strcmp(p, "s") == 0 || strcmp(p, "socket") == 0)
            *mask |= KIND_BIT(KIND_SOCKET);
        else if (strcmp(p, "b") == 0 || strcmp(p, "block") == 0 ||
                 strcmp(p, "block-device") == 0)
            *mask |= KIND_BIT(KIND_BLOCK);
        else if (strcmp(p, "c") == 0 || strcmp(p, "char") == 0 ||
                 strcmp(p, "char-device") == 0)
            *mask |= KIND_BIT(KIND_CHAR);
        else if (strcmp(p, "x") == 0 || strcmp(p, "executable") == 0 ||
                 strcmp(p, "exec") == 0)
            *want_exec = true;
        else if (strcmp(p, "e") == 0 || strcmp(p, "empty") == 0)
            *want_empty = true;
        else {
            ok = false;
            break;
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    free(copy);
    return ok;
}

static bool parse_size_spec(const char *s, enum cmp_op *cmp, uint64_t *n,
                            uint64_t *unit, uint64_t default_unit,
                            bool fd_style) {
    if (!s || !*s)
        return false;
    const char *p = s;
    if (*p == '+') {
        *cmp = fd_style ? CMP_GE : CMP_GT;
        p++;
    } else if (*p == '-') {
        *cmp = fd_style ? CMP_LE : CMP_LT;
        p++;
    } else {
        *cmp = CMP_EQ;
    }
    if (!isdigit((unsigned char)*p))
        return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(p, &end, 10);
    if (errno || end == p)
        return false;
    uint64_t u = default_unit;
    if (!*end) {
        if (fd_style)
            return false;
    } else {
        if (end[1] != '\0')
            return false;
        switch (*end) {
        case 'c': u = 1; break;
        case 'w': u = 2; break;
        case 'b': u = fd_style ? 1 : 512; break;
        case 'k': case 'K': u = 1024; break;
        case 'm': case 'M': u = 1024ull * 1024; break;
        case 'g': case 'G': u = 1024ull * 1024 * 1024; break;
        default: return false;
        }
    }
    *n = (uint64_t)v;
    *unit = u;
    return true;
}

static bool parse_cmp_value(const char *s, enum cmp_op *cmp, int64_t *value) {
    if (!s || !*s)
        return false;
    const char *p = s;
    if (*p == '+') {
        *cmp = CMP_GT;
        p++;
    } else if (*p == '-') {
        /* find accepts negative? treat as less-than magnitude */
        *cmp = CMP_LT;
        p++;
    } else {
        *cmp = CMP_EQ;
    }
    if (!isdigit((unsigned char)*p))
        return false;
    char *end = NULL;
    errno = 0;
    long long v = strtoll(p, &end, 10);
    if (errno || end == p || *end)
        return false;
    *value = (int64_t)v;
    return true;
}

static bool parse_perm_symbolic(const char *p, uint32_t *mode_out) {
    uint32_t total = 0;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t clen = comma ? (size_t)(comma - p) : strlen(p);
        if (clen == 0)
            return false;
        uint32_t who = 0;
        size_t i = 0;
        while (i < clen) {
            char c = p[i];
            if (c == 'u') { who |= 0700; i++; }
            else if (c == 'g') { who |= 0070; i++; }
            else if (c == 'o') { who |= 0007; i++; }
            else if (c == 'a') { who |= 0777; i++; }
            else break;
        }
        if (who == 0)
            who = 0777;
        if (i >= clen)
            return false;
        char action = p[i++];
        if (action != '+' && action != '-' && action != '=')
            return false;
        uint32_t perms = 0;
        for (; i < clen; i++) {
            switch (p[i]) {
            case 'r': perms |= 0444; break;
            case 'w': perms |= 0222; break;
            case 'x': case 'X': perms |= 0111; break;
            case 's': perms |= 06000; break;
            case 't': perms |= 01000; break;
            default: return false;
            }
        }
        if (action == '+')
            total |= perms & who;
        else if (action == '=')
            total |= perms & who;
        else
            total |= (who & 0777) & ~perms;
        if (!comma) {
            p += clen;
            break;
        }
        p = comma + 1;
    }
    *mode_out = total & 07777;
    return true;
}

static bool parse_perm_spec(const char *s, uint32_t *mode, int *op) {
    if (!s || !*s)
        return false;
    const char *p = s;
    if (*p == '-') {
        *op = PERM_ALL;
        p++;
    } else if (*p == '/') {
        *op = PERM_ANY;
        p++;
    } else {
        *op = PERM_EXACT;
    }
    if (!*p)
        return false;
    if (*p >= '0' && *p <= '7') {
        uint64_t v = 0;
        for (; *p; p++) {
            if (*p < '0' || *p > '7')
                return false;
            v = v * 8 + (uint64_t)(*p - '0');
            if (v > 07777)
                return false;
        }
        *mode = (uint32_t)v;
        return true;
    }
    return parse_perm_symbolic(p, mode);
}

static bool parse_color_mode(const char *s, int *out) {
    if (strcmp(s, "auto") == 0)
        *out = 0;
    else if (strcmp(s, "always") == 0)
        *out = 1;
    else if (strcmp(s, "never") == 0)
        *out = 2;
    else
        return false;
    return true;
}

static bool parse_u32_arg(const char *s, uint32_t *out) {
    uint64_t v;
    if (!parse_u64(s, &v) || v > UINT32_MAX)
        return false;
    *out = (uint32_t)v;
    return true;
}

static bool parse_i64_arg(const char *s, int64_t *out) {
    if (!s || !*s)
        return false;
    char *end = NULL;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    if (errno || end == s || *end || v < 0)
        return false;
    *out = v;
    return true;
}

static bool parse_uid_arg(const char *s, uint32_t *out) {
    uint64_t v;
    if (parse_u64(s, &v) && v <= UINT32_MAX) {
        *out = (uint32_t)v;
        return true;
    }
    struct passwd *pw = getpwnam(s);
    if (!pw)
        return false;
    *out = (uint32_t)pw->pw_uid;
    return true;
}

static bool parse_gid_arg(const char *s, uint32_t *out) {
    uint64_t v;
    if (parse_u64(s, &v) && v <= UINT32_MAX) {
        *out = (uint32_t)v;
        return true;
    }
    struct group *gr = getgrnam(s);
    if (!gr)
        return false;
    *out = (uint32_t)gr->gr_gid;
    return true;
}

static struct pred *parse_owner_pred(const char *spec, char **errmsg) {
    char *copy = xstrdup(spec ? spec : "");
    char *colon = strchr(copy, ':');
    char *up = copy;
    char *gp = NULL;
    if (colon) {
        *colon = '\0';
        gp = colon + 1;
    }
    bool uid_ok = false, uid_neg = false, gid_ok = false, gid_neg = false;
    uint32_t uid = 0, gid = 0;
    if (up && *up) {
        if (*up == '!') { uid_neg = true; up++; }
        if (*up) {
            if (!parse_uid_arg(up, &uid)) {
                *errmsg = fmt_err("invalid owner user: %s", up);
                free(copy);
                return NULL;
            }
            uid_ok = true;
        }
    }
    if (gp && *gp) {
        if (*gp == '!') { gid_neg = true; gp++; }
        if (*gp) {
            if (!parse_gid_arg(gp, &gid)) {
                *errmsg = fmt_err("invalid owner group: %s", gp);
                free(copy);
                return NULL;
            }
            gid_ok = true;
        }
    }
    free(copy);
    return pred_owner(uid_ok, uid, uid_neg, gid_ok, gid, gid_neg);
}

static struct pred *parse_fd_time_pred(const char *spec, bool within,
                                       char **errmsg) {
    int64_t sec = 0;
    long nsec = 0;
    if (parse_date_time(spec, &sec, &nsec))
        return pred_time_cmp(within ? CMP_GT : CMP_LT, sec, nsec);
    bool ok = false;
    int64_t dur = parse_duration_seconds(spec, &ok);
    if (!ok) {
        *errmsg = fmt_err("invalid date/duration: %s", spec);
        return NULL;
    }
    if (within)
        return pred_age(CMP_LE, dur, 1, false);
    return pred_age(CMP_GT, dur, 1, false);
}

static bool read_files0_roots(const char *path, struct str_vec *roots,
                              char **errmsg) {
    int fd;
    bool close_fd = false;
    if (strcmp(path, "-") == 0) {
        fd = STDIN_FILENO;
    } else {
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            *errmsg = fmt_err("cannot open -files0-from %s: %s", path,
                              strerror(errno));
            return false;
        }
        close_fd = true;
    }
    char buf[8192];
    char *acc = NULL;
    size_t alen = 0, acap = 0;
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            *errmsg = fmt_err("read error on -files0-from %s: %s", path,
                              strerror(errno));
            free(acc);
            if (close_fd) close(fd);
            return false;
        }
        if (n == 0)
            break;
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\0') {
                if (alen > 0) {
                    char *r = xstrndup(acc, alen);
                    sv_push(roots, r);
                    free(r);
                }
                alen = 0;
            } else {
                if (alen + 2 > acap) {
                    acap = acap ? acap * 2 : 256;
                    acc = xrealloc(acc, acap);
                }
                acc[alen++] = buf[i];
            }
        }
    }
    if (alen > 0) {
        char *r = xstrndup(acc, alen);
        sv_push(roots, r);
        free(r);
    }
    free(acc);
    if (close_fd)
        close(fd);
    return true;
}


static bool smart_ci(int case_mode, const char *pattern) {
    if (case_mode == 1)
        return true;
    if (case_mode == 2)
        return false;
    return str_no_upper(pattern);
}

/* ------------------------------------------------------------------ */
/* Usage / version                                                     */
/* ------------------------------------------------------------------ */
static void print_usage(FILE *fp) {
    fprintf(fp,
"fnd %s - multithreaded directory traversal engine\n"
"\n"
"Usage (find mode, default):\n"
"  fnd [OPTIONS] [PATH]... EXPRESSION\n"
"\n"
"Usage (fd-compatible mode):\n"
"  fnd --mode=fd [OPTIONS] [PATTERN] [PATH]...\n"
"\n"
"Mode selection:\n"
"  --mode fd|find            select invocation style (default: find)\n"
"\n"
"fd-style options:\n"
"  -H, --hidden              show hidden entries\n"
"  -I, --no-ignore           do not respect ignore files\n"
"  -u, --unrestricted        show hidden and do not respect ignore files\n"
"  -g, --glob                match PATTERN as a glob\n"
"  -F, --fixed-strings       match PATTERN as a literal substring\n"
"  -e, --extension EXT       filter by file extension (repeatable)\n"
"  -E, --exclude GLOB        exclude paths matching GLOB (repeatable)\n"
"  -t, --type TYPE           filter by type: f d l x e s p b c\n"
"  -d, --max-depth N         maximum search depth\n"
"      --min-depth N         minimum search depth\n"
"  -p, --full-path           match against the full path\n"
"  -a, --absolute-path       print absolute paths\n"
"  -L, --follow              follow symlinks\n"
"  -i, --ignore-case         case-insensitive matching\n"
"  -s, --case-sensitive      case-sensitive matching\n"
"  -0, --print0              separate results with NUL\n"
"  -j, --threads N           number of worker threads\n"
"  -c, --color WHEN          auto, always, never\n"
"  -S, --size SPEC           size filter, e.g. +10k, -1M\n"
"      --changed-within DUR  modified within duration (e.g. 10m, 2h, 1d)\n"
"      --changed-before DUR  modified before duration\n"
"      --max-results N       stop after N results\n"
"      --no-require-git      respect .gitignore outside git repositories\n"
"      --no-ignore-parent    do not read ignore files from parent dirs\n"
"      --ignore-file PATH    add a custom gitignore-format ignore file (repeatable)\n"
"      --no-global-ignore-file  do not read global git ignore files\n"
"  -q, --quiet               suppress error messages\n"
"      --stats               print internal traversal statistics to stderr\n"
"      --and PATTERN         require an additional pattern (repeatable)\n"
"  -o, --owner USER[:GRP]    filter by owner/group (prefix ! to exclude)\n"
"      --prune               do not descend into matched directories\n"
"      --one-file-system     stay on the starting filesystem\n"
"      --strip-cwd-prefix[=auto|always|never]  control leading ./ prefix\n"
"  -x, --exec CMD...         run command for each result ({} placeholder)\n"
"  -X, --exec-batch CMD...   run command once with all results\n"
"      --batch-size N        split --exec-batch arguments into batches\n"
"      --newer DATE          alias for --changed-within (date or duration)\n"
"      --older DATE          alias for --changed-before\n"
"\n"
"find-style predicates/actions (default mode):\n"
"  -name GLOB  -iname GLOB  -path GLOB  -ipath GLOB\n"
"  -type TYPE  -size SPEC   -mtime N   -mmin N  -perm MODE  -empty\n"
"  -newer FILE -newermt DATE -links N -inum N -samefile FILE\n"
"  -xdev / -mount  -prune  -depth  -files0-from FILE\n"
"  -print  -print0  -printf FMT  -ls  -delete  -quit\n"
"  -exec CMD ... ; | +    -execdir CMD ... ; | +\n"
"  -not / !    -o / -or     -a / -and  ( expression )\n"
"  -maxdepth N -mindepth N\n"
"  -P / -H / -L  -j/--threads N  --color WHEN  --stats  -q/--quiet\n"
"\n"
"find-mode opt-in fd features (defaults stay GNU find compatible):\n"
"  --no-hidden                exclude hidden entries\n"
"  --ignore / --no-ignore     enable/disable ignore files (.gitignore etc.)\n"
"  --ignore-file PATH  --no-require-git  --no-ignore-parent\n"
"  --no-global-ignore-file\n"
"  --format TEMPLATE  --list-details  --hyperlink[=WHEN]\n"
"  --max-results N  --batch-size N  --parallel-exec (parallel batch -exec ... +)\n"
"\n"
"  -h, --help                show this help\n"
"  -V, --version             show version\n",
            FND_VERSION);
}

/* ------------------------------------------------------------------ */
/* find mode expression parser                                         */
/* ------------------------------------------------------------------ */
struct find_parser {
    int argc;
    char **argv;
    int pos;
    struct options *opt;
    char **errmsg;
    bool failed;
};

static struct expr *fp_parse_expr(struct find_parser *fp);

static void fp_error(struct find_parser *fp, const char *fmt, ...) {
    if (fp->failed)
        return;
    fp->failed = true;
    va_list ap;
    va_start(ap, fmt);
    char *msg = NULL;
    if (vasprintf(&msg, fmt, ap) < 0)
        msg = xstrdup("invalid expression");
    va_end(ap);
    *fp->errmsg = msg;
}

static const char *fp_tok(struct find_parser *fp) {
    return fp->pos < fp->argc ? fp->argv[fp->pos] : NULL;
}

static const char *fp_need(struct find_parser *fp, const char *optname) {
    if (fp->pos >= fp->argc) {
        fp_error(fp, "option %s requires an argument", optname);
        return NULL;
    }
    return fp->argv[fp->pos++];
}

static bool fp_is_primary_start(const char *tok) {
    if (!tok)
        return false;
    if (strcmp(tok, "(") == 0 || strcmp(tok, "!") == 0 || strcmp(tok, "-not") == 0)
        return true;
    if (tok[0] != '-' || tok[1] == '\0')
        return false;
    return true;
}

static struct expr *fp_parse_exec(struct find_parser *fp, bool execdir) {
    struct str_vec args = {0};
    bool batch = false;
    bool terminated = false;
    while (fp->pos < fp->argc) {
        const char *t = fp->argv[fp->pos++];
        if (strcmp(t, ";") == 0) {
            terminated = true;
            batch = false;
            break;
        }
        if (strcmp(t, "+") == 0) {
            terminated = true;
            batch = true;
            break;
        }
        sv_push(&args, t);
    }
    if (!terminated) {
        fp_error(fp, "missing ';' or '+' for -exec");
        sv_free(&args);
        return NULL;
    }
    if (args.n == 0) {
        fp_error(fp, "-exec requires a command");
        sv_free(&args);
        return NULL;
    }
    struct exec_spec *spec = exec_spec_new(batch, execdir, false,
                                           args.v, args.n);
    sv_free(&args);
    fp->opt->find_has_action = true;
    return expr_pred(pred_exec(spec));
}

static struct expr *fp_parse_primary(struct find_parser *fp) {
    const char *tok = fp_tok(fp);
    if (!tok) {
        fp_error(fp, "missing expression");
        return NULL;
    }
    if (strcmp(tok, "(") == 0) {
        fp->pos++;
        struct expr *e = fp_parse_expr(fp);
        if (!e)
            return NULL;
        const char *close = fp_tok(fp);
        if (!close || strcmp(close, ")") != 0) {
            fp_error(fp, "missing ')'");
            expr_free(e);
            return NULL;
        }
        fp->pos++;
        return e;
    }
    fp->pos++;

    if (strcmp(tok, "-name") == 0 || strcmp(tok, "-iname") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        return expr_pred(pred_glob(PRED_GLOB_BASENAME, arg, tok[1] == 'i', false));
    }
    if (strcmp(tok, "-path") == 0 || strcmp(tok, "-ipath") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        return expr_pred(pred_glob(PRED_GLOB_PATH, arg, tok[1] == 'i', false));
    }
    if (strcmp(tok, "-type") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        uint32_t mask = 0;
        bool wx = false, we = false;
        if (!parse_type_list(arg, &mask, &wx, &we)) {
            fp_error(fp, "invalid -type argument: %s", arg);
            return NULL;
        }
        return expr_pred(pred_type(mask, wx, we));
    }
    if (strcmp(tok, "-size") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        enum cmp_op cmp;
        uint64_t n, unit;
        if (!parse_size_spec(arg, &cmp, &n, &unit, 512, false)) {
            fp_error(fp, "invalid -size argument: %s", arg);
            return NULL;
        }
        return expr_pred(pred_size(cmp, n, unit, true));
    }
    if (strcmp(tok, "-mtime") == 0 || strcmp(tok, "-mmin") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        enum cmp_op cmp;
        int64_t val;
        if (!parse_cmp_value(arg, &cmp, &val)) {
            fp_error(fp, "invalid %s argument: %s", tok, arg);
            return NULL;
        }
        uint64_t unit = (strcmp(tok, "-mmin") == 0) ? 60 : 86400;
        return expr_pred(pred_age(cmp, val, unit, true));
    }
    if (strcmp(tok, "-perm") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        uint32_t mode;
        int op;
        if (!parse_perm_spec(arg, &mode, &op)) {
            fp_error(fp, "invalid -perm argument: %s", arg);
            return NULL;
        }
        return expr_pred(pred_perm(mode, op));
    }
    if (strcmp(tok, "-empty") == 0)
        return expr_pred(pred_empty());
    if (strcmp(tok, "-true") == 0)
        return expr_pred(pred_true());
    if (strcmp(tok, "-false") == 0)
        return expr_pred(pred_false());
    if (strcmp(tok, "-regex") == 0 || strcmp(tok, "-iregex") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        char *wrapped = NULL;
        if (asprintf(&wrapped, "^(?:%s)$", arg) < 0)
            return NULL;
        char *err = NULL;
        struct pred *p = pred_regex(true, wrapped, tok[1] == 'i', &err);
        free(wrapped);
        if (!p) {
            fp_error(fp, "%s", err ? err : "invalid regex");
            free(err);
            return NULL;
        }
        return expr_pred(p);
    }
    if (strcmp(tok, "-newer") == 0 || strcmp(tok, "-newermt") == 0 ||
        (strncmp(tok, "-newer", 6) == 0 && strlen(tok) == 8)) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        int64_t sec = 0;
        long nsec = 0;
        int field = 0; /* candidate: mtime */
        char x = 'm', y = 'm';
        if (strcmp(tok, "-newermt") == 0) {
            y = 't';
        } else if (strlen(tok) == 8) {
            x = tok[6];
            y = tok[7];
        }
        if (!strchr("acm", x) || !strchr("acmBt", y)) {
            fp_error(fp, "invalid -newerXY token: %s", tok);
            return NULL;
        }
        if (x == 'a') field = 1;
        else if (x == 'c') field = 2;
        if (y == 't') {
            if (!parse_date_time(arg, &sec, &nsec)) {
                fp_error(fp, "invalid date/time for %s: %s", tok, arg);
                return NULL;
            }
        } else {
            struct statx stx;
            unsigned mask = STATX_BASIC_STATS |
                            (y == 'B' ? STATX_BTIME : 0);
            if (statx(AT_FDCWD, arg, 0, mask, &stx) != 0) {
                fp_error(fp, "cannot stat %s reference %s: %s", tok, arg,
                         strerror(errno));
                return NULL;
            }
            if (y == 'B') {
                if (!(stx.stx_mask & STATX_BTIME)) {
                    fp_error(fp, "%s reference has no birth time: %s", tok, arg);
                    return NULL;
                }
                sec = (int64_t)stx.stx_btime.tv_sec;
                nsec = (long)stx.stx_btime.tv_nsec;
            } else if (y == 'a') {
                sec = (int64_t)stx.stx_atime.tv_sec;
                nsec = (long)stx.stx_atime.tv_nsec;
            } else if (y == 'c') {
                sec = (int64_t)stx.stx_ctime.tv_sec;
                nsec = (long)stx.stx_ctime.tv_nsec;
            } else {
                sec = (int64_t)stx.stx_mtime.tv_sec;
                nsec = (long)stx.stx_mtime.tv_nsec;
            }
        }
        return expr_pred(pred_time_cmp_field(CMP_GT, sec, nsec, field));
    }
    if (strcmp(tok, "-links") == 0 || strcmp(tok, "-inum") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        enum cmp_op cmp;
        int64_t val;
        if (!parse_cmp_value(arg, &cmp, &val) || val < 0) {
            fp_error(fp, "invalid %s argument: %s", tok, arg);
            return NULL;
        }
        if (strcmp(tok, "-links") == 0)
            return expr_pred(pred_links(cmp, (uint64_t)val));
        return expr_pred(pred_inum(cmp, (uint64_t)val));
    }
    if (strcmp(tok, "-samefile") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        struct statx stx;
        if (statx(AT_FDCWD, arg, 0, STATX_BASIC_STATS, &stx) != 0) {
            fp_error(fp, "cannot stat -samefile reference %s: %s", arg,
                     strerror(errno));
            return NULL;
        }
        uint64_t dev = (uint64_t)makedev(stx.stx_dev_major, stx.stx_dev_minor);
        return expr_pred(pred_samefile(dev, (uint64_t)stx.stx_ino));
    }
    if (strcmp(tok, "-xdev") == 0 || strcmp(tok, "-mount") == 0) {
        fp->opt->one_file_system = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "-depth") == 0) {
        fp->opt->depth_first = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "-prune") == 0)
        return expr_pred(pred_new(PRED_PRUNE));
    if (strcmp(tok, "-print") == 0) {
        fp->opt->find_has_action = true;
        return expr_pred(pred_new(PRED_PRINT));
    }
    if (strcmp(tok, "-print0") == 0) {
        fp->opt->find_has_action = true;
        fp->opt->print0 = true;
        return expr_pred(pred_new(PRED_PRINT0));
    }
    if (strcmp(tok, "-delete") == 0) {
        fp->opt->find_has_action = true;
        return expr_pred(pred_new(PRED_DELETE));
    }
    if (strcmp(tok, "-quit") == 0) {
        fp->opt->find_has_action = true;
        return expr_pred(pred_new(PRED_QUIT));
    }
    if (strcmp(tok, "-printf") == 0) {
        const char *fmt = fp_need(fp, tok);
        if (!fmt)
            return NULL;
        fp->opt->find_has_action = true;
        return expr_pred(pred_printf(fmt));
    }
    if (strcmp(tok, "-fprint") == 0 || strcmp(tok, "-fprint0") == 0) {
        const char *path = fp_need(fp, tok);
        if (!path)
            return NULL;
        fp->opt->find_has_action = true;
        return expr_pred(pred_fprint(tok[7] == '0' ? PRED_FPRINT0 : PRED_FPRINT,
                                     path, NULL));
    }
    if (strcmp(tok, "-fprintf") == 0) {
        const char *path = fp_need(fp, tok);
        if (!path)
            return NULL;
        const char *fmt = fp_need(fp, tok);
        if (!fmt)
            return NULL;
        fp->opt->find_has_action = true;
        return expr_pred(pred_fprint(PRED_FPRINTF, path, fmt));
    }
    if (strcmp(tok, "-ls") == 0) {
        fp->opt->find_has_action = true;
        return expr_pred(pred_new(PRED_LS));
    }
    if (strcmp(tok, "-exec") == 0 || strcmp(tok, "-execdir") == 0)
        return fp_parse_exec(fp, strcmp(tok, "-execdir") == 0);
    if (strcmp(tok, "-maxdepth") == 0 || strcmp(tok, "-mindepth") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        uint32_t v;
        if (!parse_u32_arg(arg, &v)) {
            fp_error(fp, "invalid %s argument: %s", tok, arg);
            return NULL;
        }
        if (tok[1] == 'm' && tok[2] == 'a')
            fp->opt->max_depth = v;
        else
            fp->opt->min_depth = v;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "-P") == 0) {
        fp->opt->no_follow = true;
        fp->opt->follow = false;
        fp->opt->follow_cmdline = false;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "-L") == 0) {
        fp->opt->follow = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "-H") == 0) {
        fp->opt->follow_cmdline = true;
        return expr_pred(pred_true());
    }
    /* opt-in fd-style global options usable before or after roots */
    if (strcmp(tok, "--hidden") == 0) {
        fp->opt->show_hidden = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--no-hidden") == 0) {
        fp->opt->show_hidden = false;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--ignore") == 0) {
        fp->opt->ignore_enabled = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--no-ignore") == 0) {
        fp->opt->ignore_enabled = false;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--stats") == 0) {
        fp->opt->stats = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--quiet") == 0 || strcmp(tok, "-q") == 0) {
        fp->opt->quiet = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--no-require-git") == 0) {
        fp->opt->require_git = false;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--no-ignore-parent") == 0) {
        fp->opt->ignore_parent = false;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--no-global-ignore-file") == 0) {
        fp->opt->global_ignore = false;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--parallel-exec") == 0) {
        fp->opt->parallel_exec = true;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "--list-details") == 0) {
        fp->opt->list_details = true;
        return expr_pred(pred_true());
    }
    {
        const char *val = NULL;
        if (long_opt_match(tok, "--ignore-file", &val)) {
            if (val && !*val) {
                fp_error(fp, "option --ignore-file requires an argument");
                return NULL;
            }
            if (!val) {
                val = fp_need(fp, tok);
                if (!val)
                    return NULL;
            }
            options_add_ignore_file(fp->opt, val);
            fp->opt->ignore_enabled = true;
            return expr_pred(pred_true());
        }
        if (long_opt_match(tok, "--threads", &val)) {
            if (!val) {
                val = fp_need(fp, tok);
                if (!val)
                    return NULL;
            }
            uint64_t v;
            if (!parse_u64(val, &v) || v < 1 || v > 1024) {
                fp_error(fp, "invalid thread count: %s", val);
                return NULL;
            }
            fp->opt->threads = (int)v;
            return expr_pred(pred_true());
        }
        if (long_opt_match(tok, "--color", &val)) {
            if (!val) {
                val = fp_need(fp, tok);
                if (!val)
                    return NULL;
            }
            if (!parse_color_mode(val, &fp->opt->color_mode)) {
                fp_error(fp, "invalid color mode: %s", val);
                return NULL;
            }
            return expr_pred(pred_true());
        }
        if (long_opt_match(tok, "--format", &val)) {
            if (val && !*val) {
                fp_error(fp, "option --format requires an argument");
                return NULL;
            }
            if (!val) {
                val = fp_need(fp, tok);
                if (!val)
                    return NULL;
            }
            free(fp->opt->format);
            fp->opt->format = xstrdup(val);
            return expr_pred(pred_true());
        }
        if (long_opt_match(tok, "--max-results", &val)) {
            if (!val) {
                val = fp_need(fp, tok);
                if (!val)
                    return NULL;
            }
            int64_t v;
            if (!parse_i64_arg(val, &v)) {
                fp_error(fp, "invalid max-results: %s", val);
                return NULL;
            }
            fp->opt->max_results = v;
            return expr_pred(pred_true());
        }
        if (long_opt_match(tok, "--batch-size", &val)) {
            if (!val) {
                val = fp_need(fp, tok);
                if (!val)
                    return NULL;
            }
            uint64_t v;
            if (!parse_u64(val, &v) || v > UINT32_MAX) {
                fp_error(fp, "invalid --batch-size: %s", val);
                return NULL;
            }
            fp->opt->batch_size = (uint32_t)v;
            return expr_pred(pred_true());
        }
        if (long_opt_match(tok, "--hyperlink", &val) ||
            long_opt_match(tok, "--hyperlinks", &val)) {
            if (!val)
                fp->opt->hyperlink_mode = 2;
            else if (strcmp(val, "always") == 0)
                fp->opt->hyperlink_mode = 1;
            else if (strcmp(val, "never") == 0)
                fp->opt->hyperlink_mode = 0;
            else if (strcmp(val, "auto") == 0)
                fp->opt->hyperlink_mode = 2;
            else {
                fp_error(fp, "invalid --hyperlink value: %s", val);
                return NULL;
            }
            return expr_pred(pred_true());
        }
    }
    if (strcmp(tok, "--threads") == 0 || strcmp(tok, "-j") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        uint64_t v;
        if (!parse_u64(arg, &v) || v < 1 || v > 1024) {
            fp_error(fp, "invalid thread count: %s", arg);
            return NULL;
        }
        fp->opt->threads = (int)v;
        return expr_pred(pred_true());
    }
    if (strncmp(tok, "-j", 2) == 0 && isdigit((unsigned char)tok[2])) {
        uint64_t v;
        if (!parse_u64(tok + 2, &v) || v < 1 || v > 1024) {
            fp_error(fp, "invalid thread count: %s", tok + 2);
            return NULL;
        }
        fp->opt->threads = (int)v;
        return expr_pred(pred_true());
    }
    if (strcmp(tok, "-E") == 0 || strcmp(tok, "--exclude") == 0) {
        const char *arg = fp_need(fp, tok);
        if (!arg)
            return NULL;
        exclude_list_add(fp->opt->excludes, arg);
        return expr_pred(pred_true());
    }
    if (tok[0] == '-') {
        if (fd_style_option(tok))
            fp_error(fp, "unsupported expression token: %s "
                         "(fd-style option; use --mode=fd)", tok);
        else
            fp_error(fp, "unsupported expression token: %s", tok);
        return NULL;
    }
    fp_error(fp, "unexpected argument in expression: %s", tok);
    return NULL;
}

static struct expr *fp_parse_unary(struct find_parser *fp) {
    int neg = 0;
    for (;;) {
        const char *tok = fp_tok(fp);
        if (tok && (strcmp(tok, "!") == 0 || strcmp(tok, "-not") == 0)) {
            neg++;
            fp->pos++;
        } else {
            break;
        }
    }
    struct expr *e = fp_parse_primary(fp);
    if (!e)
        return NULL;
    while (neg-- > 0)
        e = expr_not(e);
    return e;
}

static struct expr *fp_parse_and(struct find_parser *fp) {
    size_t cap = 4, n = 0;
    struct expr **kids = xmalloc(cap * sizeof(*kids));
    for (;;) {
        const char *tok = fp_tok(fp);
        if (!tok || strcmp(tok, ")") == 0 || strcmp(tok, "-o") == 0 ||
            strcmp(tok, "-or") == 0)
            break;
        if (strcmp(tok, "-a") == 0 || strcmp(tok, "-and") == 0) {
            fp->pos++;
            if (!fp_tok(fp)) {
                fp_error(fp, "missing expression after %s", tok);
                break;
            }
            continue;
        }
        if (!fp_is_primary_start(tok)) {
            fp_error(fp, "unexpected token: %s", tok);
            break;
        }
        struct expr *u = fp_parse_unary(fp);
        if (!u)
            break;
        if (n == cap) {
            cap *= 2;
            kids = xrealloc(kids, cap * sizeof(*kids));
        }
        kids[n++] = u;
    }
    if (fp->failed) {
        for (size_t i = 0; i < n; i++)
            expr_free(kids[i]);
        free(kids);
        return NULL;
    }
    return expr_and(kids, n);
}

static struct expr *fp_parse_or(struct find_parser *fp) {
    struct expr *first = fp_parse_and(fp);
    if (!first)
        return NULL;
    const char *tok = fp_tok(fp);
    if (!tok || (strcmp(tok, "-o") != 0 && strcmp(tok, "-or") != 0))
        return first;
    size_t cap = 4, n = 0;
    struct expr **kids = xmalloc(cap * sizeof(*kids));
    kids[n++] = first;
    while ((tok = fp_tok(fp)) && (strcmp(tok, "-o") == 0 || strcmp(tok, "-or") == 0)) {
        fp->pos++;
        struct expr *rhs = fp_parse_and(fp);
        if (!rhs) {
            for (size_t i = 0; i < n; i++)
                expr_free(kids[i]);
            free(kids);
            return NULL;
        }
        if (n == cap) {
            cap *= 2;
            kids = xrealloc(kids, cap * sizeof(*kids));
        }
        kids[n++] = rhs;
    }
    return expr_or(kids, n);
}

static struct expr *fp_parse_expr(struct find_parser *fp) {
    return fp_parse_or(fp);
}

/* ------------------------------------------------------------------ */
/* fd mode                                                             */
/* ------------------------------------------------------------------ */
struct fd_parse_state {
    int case_mode; /* 0 smart, 1 insensitive, 2 sensitive */
    int match_mode; /* 0 regex, 1 glob, 2 fixed */
    struct str_vec exts;
    struct str_vec pred_specs; /* serialized extra predicate specs */
    bool has_type;
    uint32_t type_mask;
    bool type_exec, type_empty;
    struct str_vec size_specs;
    struct str_vec within_specs;
    struct str_vec before_specs;
    struct str_vec and_specs;
    struct str_vec owner_specs;
    bool pattern_set;
    char *pattern;
    bool roots_set;
    bool strip_set;
    struct str_vec roots;
    struct str_vec ignore_files;
    bool end_opts;
    char **errmsg;
};

static bool fd_add_ext(struct fd_parse_state *st, const char *v) {
    const char *p = v;
    if (*p == '.')
        p++;
    if (!*p) {
        *st->errmsg = fmt_err("invalid extension: %s", v);
        return false;
    }
    sv_push(&st->exts, p);
    return true;
}

static bool fd_take_arg(int argc, char **argv, int *i, const char *arg,
                        size_t off, const char *optname, const char **out,
                        char **errmsg) {
    if (arg[off] != '\0') {
        *out = arg + off;
        return true;
    }
    if (*i + 1 >= argc) {
        *errmsg = fmt_err("option %s requires an argument", optname);
        return false;
    }
    *out = argv[++(*i)];
    return true;
}

/* Forward declaration for the real long-option handler. */
static bool fd_handle_long_opt(struct fd_parse_state *st, struct options *opt,
                               int argc, char **argv, int *i, const char *arg);

static bool fd_add_filter_pred(struct options *opt, struct expr ***kids,
                               size_t *nkids, size_t *cap, struct expr *e) {
    if (*nkids == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *kids = xrealloc(*kids, *cap * sizeof(**kids));
    }
    (*kids)[(*nkids)++] = e;
    return true;
}

static bool fd_parse_exec_spec(struct fd_parse_state *st,
                               struct options *opt, int argc, char **argv,
                               int *i, bool batch) {
    int start = *i + 1;
    int end = start;
    while (end < argc && strcmp(argv[end], ";") != 0)
        end++;
    if (end == start) {
        *st->errmsg = fmt_err("option %s requires a command",
                              batch ? "--exec-batch" : "--exec");
        return false;
    }
    if (opt->fd_exec) {
        *st->errmsg = fmt_err("only one --exec/--exec-batch is supported");
        return false;
    }
    opt->fd_exec = exec_spec_new(batch, false, true, argv + start,
                                 (size_t)(end - start));
    if (end < argc && strcmp(argv[end], ";") == 0)
        *i = end + 1;
    else
        *i = argc;
    return true;
}

/* Main fd-mode parser. */
static int parse_fd_mode(int argc, char **argv, struct options *opt, char **errmsg,
                         struct str_vec *roots_out) {
    struct fd_parse_state st;
    memset(&st, 0, sizeof(st));
    st.errmsg = errmsg;
    opt->excludes = xcalloc(1, sizeof(*opt->excludes));

    int i;
    int rc = 0;
    for (i = 1; i < argc && !st.end_opts; ) {
        const char *arg = argv[i];
        if (strcmp(arg, "-x") == 0 || strcmp(arg, "--exec") == 0 ||
            strcmp(arg, "-X") == 0 || strcmp(arg, "--exec-batch") == 0) {
            bool batch = (arg[1] == 'X' || strcmp(arg, "--exec-batch") == 0);
            if (!fd_parse_exec_spec(&st, opt, argc, argv, &i, batch)) {
                rc = -1;
                goto done;
            }
            continue;
        }
        if (strcmp(arg, "--") == 0) {
            st.end_opts = true;
            i++;
            break;
        }
        if (arg[0] != '-' || arg[1] == '\0') {
            if (!st.pattern_set) {
                st.pattern = xstrdup(arg);
                st.pattern_set = true;
            } else {
                sv_push(&st.roots, arg);
            }
            i++;
            continue;
        }
        if (arg[1] == '-') {
            if (!fd_handle_long_opt(&st, opt, argc, argv, &i, arg)) {
                rc = -1;
                goto done;
            }
            i++;
            continue;
        }
        if (find_style_option(arg)) {
            *errmsg = fmt_err("find-style option %s is not valid in fd mode; "
                              "omit --mode or use --mode=find", arg);
            rc = -1;
            goto done;
        }
        /* Short option cluster */
        for (size_t k = 1; arg[k]; k++) {
            char c = arg[k];
            const char *val = NULL;
            switch (c) {
            case 'H': opt->show_hidden = true; break;
            case 'I': opt->ignore_enabled = false; break;
            case 'u':
                opt->show_hidden = true;
                opt->ignore_enabled = false;
                break;
            case 'i': st.case_mode = 1; break;
            case 's': st.case_mode = 2; break;
            case 'g': st.match_mode = 1; break;
            case 'F': st.match_mode = 2; break;
            case 'p': opt->full_path = true; break;
            case 'a': opt->absolute_path = true; break;
            case '0': opt->print0 = true; break;
            case 'L': opt->follow = true; break;
            case 'q': opt->quiet = true; break;
            case 'l': opt->list_details = true; break;
            case 'e':
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-e", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                if (!fd_add_ext(&st, val)) {
                    rc = -1;
                    goto done;
                }
                k = strlen(arg) - 1;
                break;
            case 'E':
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-E", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                exclude_list_add(opt->excludes, val);
                k = strlen(arg) - 1;
                break;
            case 't': {
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-t", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                st.has_type = true;
                if (!parse_type_list(val, &st.type_mask, &st.type_exec, &st.type_empty)) {
                    *errmsg = fmt_err("invalid type: %s", val);
                    rc = -1;
                    goto done;
                }
                k = strlen(arg) - 1;
                break;
            }
            case 'd': {
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-d", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                uint32_t v;
                if (!parse_u32_arg(val, &v)) {
                    *errmsg = fmt_err("invalid max depth: %s", val);
                    rc = -1;
                    goto done;
                }
                opt->max_depth = v;
                k = strlen(arg) - 1;
                break;
            }
            case 'j': {
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-j", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                uint64_t v;
                if (!parse_u64(val, &v) || v < 1 || v > 1024) {
                    *errmsg = fmt_err("invalid thread count: %s", val);
                    rc = -1;
                    goto done;
                }
                opt->threads = (int)v;
                k = strlen(arg) - 1;
                break;
            }
            case 'c': {
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-c", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                if (!parse_color_mode(val, &opt->color_mode)) {
                    *errmsg = fmt_err("invalid color mode: %s", val);
                    rc = -1;
                    goto done;
                }
                k = strlen(arg) - 1;
                break;
            }
            case 'S': {
                if (!fd_take_arg(argc, argv, &i, arg, k + 1, "-S", &val, errmsg)) {
                    rc = -1;
                    goto done;
                }
                sv_push(&st.size_specs, val);
                k = strlen(arg) - 1;
                break;
            }
            default:
                *errmsg = fmt_err("unknown option: -%c", c);
                rc = -1;
                goto done;
            }
        }
        i++;
    }

    /* Positionals after "--" */
    for (; i < argc; i++) {
        if (!st.pattern_set) {
            st.pattern = xstrdup(argv[i]);
            st.pattern_set = true;
        } else {
            sv_push(&st.roots, argv[i]);
        }
    }

    /* Roots */
    if (st.roots.n == 0) {
        sv_push(&st.roots, ".");
        opt->implicit_root = true;
    } else {
        opt->implicit_root = false;
        if (st.strip_set) {
            *errmsg = fmt_err("the argument '--strip-cwd-prefix[=<when>]' "
                              "cannot be used with '[path]...'");
            rc = -1;
            goto done;
        }
    }
    opt->nroots = st.roots.n;
    opt->roots = st.roots.v;
    st.roots.v = NULL;
    st.roots.n = st.roots.cap = 0;
    (void)roots_out;
    if (st.ignore_files.n > 0) {
        opt->n_ignore_files = st.ignore_files.n;
        opt->ignore_files = st.ignore_files.v;
        st.ignore_files.v = NULL;
        st.ignore_files.n = st.ignore_files.cap = 0;
    }

    if (!st.pattern_set) {
        st.pattern = xstrdup("");
        st.pattern_set = true;
    }

    /* Build expression from fd filters. */
    size_t cap = 8, nkids = 0;
    struct expr **kids = xmalloc(cap * sizeof(*kids));

    if (st.pattern[0] != '\0') {
        bool ci = smart_ci(st.case_mode, st.pattern);
        if (st.match_mode == 1) {
            enum pred_kind k = opt->full_path ? PRED_GLOB_PATH : PRED_GLOB_BASENAME;
            fd_add_filter_pred(opt, &kids, &nkids, &cap,
                               expr_pred(pred_glob(k, st.pattern, ci, opt->full_path)));
        } else if (st.match_mode == 2) {
            fd_add_filter_pred(opt, &kids, &nkids, &cap,
                               expr_pred(pred_fixed(opt->full_path, st.pattern, ci)));
        } else {
            char *err = NULL;
            struct pred *p = pred_regex(opt->full_path, st.pattern, ci, &err);
            if (!p) {
                *errmsg = err;
                free(kids);
                rc = -1;
                goto done;
            }
            fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(p));
        }
    }

    for (size_t k = 0; k < st.and_specs.n; k++) {
        const char *pat = st.and_specs.v[k];
        bool ci = smart_ci(st.case_mode, pat);
        if (st.match_mode == 1) {
            enum pred_kind pk = opt->full_path ? PRED_GLOB_PATH : PRED_GLOB_BASENAME;
            fd_add_filter_pred(opt, &kids, &nkids, &cap,
                               expr_pred(pred_glob(pk, pat, ci, opt->full_path)));
        } else if (st.match_mode == 2) {
            fd_add_filter_pred(opt, &kids, &nkids, &cap,
                               expr_pred(pred_fixed(opt->full_path, pat, ci)));
        } else {
            char *err = NULL;
            struct pred *p = pred_regex(opt->full_path, pat, ci, &err);
            if (!p) {
                *errmsg = err;
                rc = -1;
                goto done_kids;
            }
            fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(p));
        }
    }

    for (size_t k = 0; k < st.owner_specs.n; k++) {
        struct pred *p = parse_owner_pred(st.owner_specs.v[k], errmsg);
        if (!p) {
            rc = -1;
            goto done_kids;
        }
        fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(p));
    }

    if (st.exts.n > 0) {
        struct pred *p = pred_new(PRED_EXT_SET);
        p->u.exts.exts = xcalloc(st.exts.n, sizeof(char *));
        p->u.exts.n = st.exts.n;
        for (size_t k = 0; k < st.exts.n; k++)
            p->u.exts.exts[k] = xstrdup(st.exts.v[k]);
        p->u.exts.ci = true;
        fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(p));
    }

    if (st.has_type) {
        // An empty kind mask with no x/e must never match. If only x/e, keep
        // mask empty to allow any kind for the auxiliary check.
        fd_add_filter_pred(opt, &kids, &nkids, &cap,
                           expr_pred(pred_type(st.type_mask, st.type_exec,
                                               st.type_empty)));
    }

    for (size_t k = 0; k < st.size_specs.n; k++) {
        enum cmp_op cmp;
        uint64_t n, unit;
        if (!parse_size_spec(st.size_specs.v[k], &cmp, &n, &unit, 1, true)) {
            *errmsg = fmt_err("invalid size filter: %s", st.size_specs.v[k]);
            rc = -1;
            goto done_kids;
        }
        struct pred *sp = pred_size(cmp, n, unit, false);
        sp->u.size.files_only = true;
        fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(sp));
    }

    for (size_t k = 0; k < st.within_specs.n; k++) {
        struct pred *tp = parse_fd_time_pred(st.within_specs.v[k], true, errmsg);
        if (!tp) {
            rc = -1;
            goto done_kids;
        }
        fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(tp));
    }

    for (size_t k = 0; k < st.before_specs.n; k++) {
        struct pred *tp = parse_fd_time_pred(st.before_specs.v[k], false, errmsg);
        if (!tp) {
            rc = -1;
            goto done_kids;
        }
        fd_add_filter_pred(opt, &kids, &nkids, &cap, expr_pred(tp));
    }

    opt->expr = expr_and(kids, nkids);
    opt->expr_needs_stat = expr_requires_stat(opt->expr);
    goto done;

done_kids:
    for (size_t k = 0; k < nkids; k++)
        expr_free(kids[k]);
    free(kids);
done:
    free(st.pattern);
    sv_free(&st.exts);
    sv_free(&st.pred_specs);
    sv_free(&st.size_specs);
    sv_free(&st.within_specs);
    sv_free(&st.before_specs);
    sv_free(&st.and_specs);
    sv_free(&st.owner_specs);
    sv_free(&st.ignore_files);
    if (rc != 0)
        sv_free(&st.roots);
    return rc;
}

static bool fd_handle_long_opt(struct fd_parse_state *st, struct options *opt,
                               int argc, char **argv, int *i, const char *arg) {
    const char *name = arg + 2;
    const char *eq = strchr(name, '=');
    char *key = eq ? xstrndup(name, (size_t)(eq - name)) : xstrdup(name);
    const char *val = eq ? eq + 1 : NULL;
    bool ok = true;
    char *errmsg = NULL;
    const char *optname = name;

#define NEED_VAL() do { \
        if (!val) { \
            if (*i + 1 >= argc) { \
                *st->errmsg = fmt_err("option --%s requires an argument", key); \
                ok = false; \
                goto out; \
            } \
            val = argv[++(*i)]; \
        } \
    } while (0)

    if (strcmp(key, "hidden") == 0) {
        opt->show_hidden = true;
    } else if (strcmp(key, "no-ignore") == 0) {
        opt->ignore_enabled = false;
    } else if (strcmp(key, "unrestricted") == 0) {
        opt->show_hidden = true;
        opt->ignore_enabled = false;
    } else if (strcmp(key, "ignore-case") == 0) {
        st->case_mode = 1;
    } else if (strcmp(key, "case-sensitive") == 0) {
        st->case_mode = 2;
    } else if (strcmp(key, "glob") == 0) {
        st->match_mode = 1;
    } else if (strcmp(key, "fixed-strings") == 0) {
        st->match_mode = 2;
    } else if (strcmp(key, "full-path") == 0) {
        opt->full_path = true;
    } else if (strcmp(key, "absolute-path") == 0) {
        opt->absolute_path = true;
    } else if (strcmp(key, "print0") == 0) {
        opt->print0 = true;
    } else if (strcmp(key, "follow") == 0) {
        opt->follow = true;
    } else if (strcmp(key, "quiet") == 0) {
        opt->quiet = true;
    } else if (strcmp(key, "stats") == 0) {
        opt->stats = true;
    } else if (strcmp(key, "no-require-git") == 0) {
        opt->require_git = false;
    } else if (strcmp(key, "no-ignore-parent") == 0) {
        opt->ignore_parent = false;
    } else if (strcmp(key, "ignore-file") == 0) {
        NEED_VAL();
        sv_push(&st->ignore_files, val);
    } else if (strcmp(key, "no-global-ignore-file") == 0) {
        opt->global_ignore = false;
    } else if (strcmp(key, "help") == 0) {
        /* caller handles before parsing normally; keep as no-op */
    } else if (strcmp(key, "extension") == 0) {
        NEED_VAL();
        if (!fd_add_ext(st, val)) {
            ok = false;
            goto out;
        }
    } else if (strcmp(key, "exclude") == 0) {
        NEED_VAL();
        exclude_list_add(opt->excludes, val);
    } else if (strcmp(key, "type") == 0) {
        NEED_VAL();
        st->has_type = true;
        if (!parse_type_list(val, &st->type_mask, &st->type_exec, &st->type_empty)) {
            *st->errmsg = fmt_err("invalid type: %s", val);
            ok = false;
            goto out;
        }
    } else if (strcmp(key, "max-depth") == 0) {
        NEED_VAL();
        uint32_t v;
        if (!parse_u32_arg(val, &v)) {
            *st->errmsg = fmt_err("invalid max depth: %s", val);
            ok = false;
            goto out;
        }
        opt->max_depth = v;
    } else if (strcmp(key, "min-depth") == 0) {
        NEED_VAL();
        uint32_t v;
        if (!parse_u32_arg(val, &v)) {
            *st->errmsg = fmt_err("invalid min depth: %s", val);
            ok = false;
            goto out;
        }
        opt->min_depth = v;
    } else if (strcmp(key, "threads") == 0) {
        NEED_VAL();
        uint64_t v;
        if (!parse_u64(val, &v) || v < 1 || v > 1024) {
            *st->errmsg = fmt_err("invalid thread count: %s", val);
            ok = false;
            goto out;
        }
        opt->threads = (int)v;
    } else if (strcmp(key, "color") == 0) {
        NEED_VAL();
        if (!parse_color_mode(val, &opt->color_mode)) {
            *st->errmsg = fmt_err("invalid color mode: %s", val);
            ok = false;
            goto out;
        }
    } else if (strcmp(key, "max-results") == 0) {
        NEED_VAL();
        int64_t v;
        if (!parse_i64_arg(val, &v)) {
            *st->errmsg = fmt_err("invalid max-results: %s", val);
            ok = false;
            goto out;
        }
        opt->max_results = v;
    } else if (strcmp(key, "size") == 0) {
        NEED_VAL();
        sv_push(&st->size_specs, val);
    } else if (strcmp(key, "changed-within") == 0 ||
               strcmp(key, "changed-after") == 0 ||
               strcmp(key, "newer") == 0) {
        NEED_VAL();
        sv_push(&st->within_specs, val);
    } else if (strcmp(key, "changed-before") == 0 ||
               strcmp(key, "changed-older-than") == 0 ||
               strcmp(key, "older") == 0) {
        NEED_VAL();
        sv_push(&st->before_specs, val);
    } else if (strcmp(key, "owner") == 0) {
        NEED_VAL();
        sv_push(&st->owner_specs, val);
    } else if (strcmp(key, "and") == 0) {
        NEED_VAL();
        sv_push(&st->and_specs, val);
    } else if (strcmp(key, "one-file-system") == 0) {
        opt->one_file_system = true;
    } else if (strcmp(key, "prune") == 0) {
        opt->prune_matches = true;
    } else if (strcmp(key, "strip-cwd-prefix") == 0) {
        st->strip_set = true;
        opt->strip_cwd_prefix_set = true;
        if (!val || strcmp(val, "always") == 0)
            opt->strip_cwd_prefix = 1;
        else if (strcmp(val, "never") == 0)
            opt->strip_cwd_prefix = 2;
        else if (strcmp(val, "auto") == 0)
            opt->strip_cwd_prefix = 0;
        else {
            *st->errmsg = fmt_err("invalid --strip-cwd-prefix value: %s", val);
            ok = false;
            goto out;
        }
    } else if (strcmp(key, "batch-size") == 0) {
        NEED_VAL();
        uint64_t v;
        if (!parse_u64(val, &v) || v > UINT32_MAX) {
            *st->errmsg = fmt_err("invalid --batch-size: %s", val);
            ok = false;
            goto out;
        }
        opt->batch_size = (uint32_t)v;
    } else if (strcmp(key, "format") == 0) {
        NEED_VAL();
        free(opt->format);
        opt->format = xstrdup(val);
    } else if (strcmp(key, "list-details") == 0) {
        opt->list_details = true;
    } else if (strcmp(key, "hyperlink") == 0 ||
               strcmp(key, "hyperlinks") == 0) {
        if (!val)
            opt->hyperlink_mode = 2;
        else if (strcmp(val, "always") == 0)
            opt->hyperlink_mode = 1;
        else if (strcmp(val, "never") == 0)
            opt->hyperlink_mode = 0;
        else if (strcmp(val, "auto") == 0)
            opt->hyperlink_mode = 2;
        else {
            *st->errmsg = fmt_err("invalid --hyperlink value: %s", val);
            ok = false;
            goto out;
        }
    } else {
        *st->errmsg = fmt_err("unknown option: --%s", key);
        ok = false;
        goto out;
    }
out:
    (void)optname;
    (void)errmsg;
    free(key);
#undef NEED_VAL
    return ok;
}

/* ------------------------------------------------------------------ */
/* Public entry                                                        */
/* ------------------------------------------------------------------ */
/* Extract the explicit --mode option (fd|find).  Default is find mode.
   Returns 0 on success, -1 on error.  The returned argv excludes --mode
   and is owned by the caller (strings remain owned by the original argv). */
static int extract_mode(int argc, char **argv, bool *find_mode,
                        int *out_argc, char ***out_argv, char **errmsg) {
    char **av = xmalloc((size_t)(argc > 0 ? argc : 1) * sizeof(char *) + sizeof(char *));
    int n = 0;
    if (argc > 0)
        av[n++] = argv[0];
    bool seen = false;
    bool mode_find = true; /* default: find mode */
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) {
            while (i < argc)
                av[n++] = argv[i++];
            break;
        }
        if (strcmp(a, "--mode") == 0 || strncmp(a, "--mode=", 7) == 0) {
            if (seen) {
                *errmsg = fmt_err("option --mode specified more than once");
                free(av);
                return -1;
            }
            const char *val;
            if (strncmp(a, "--mode=", 7) == 0) {
                val = a + 7;
            } else {
                if (i + 1 >= argc) {
                    *errmsg = fmt_err("option --mode requires an argument");
                    free(av);
                    return -1;
                }
                val = argv[++i];
            }
            if (strcmp(val, "fd") == 0) {
                mode_find = false;
            } else if (strcmp(val, "find") == 0) {
                mode_find = true;
            } else {
                *errmsg = fmt_err("invalid --mode value: %s (expected fd or find)",
                                  val);
                free(av);
                return -1;
            }
            seen = true;
            continue;
        }
        av[n++] = argv[i];
    }
    av[n] = NULL;
    *find_mode = mode_find;
    *out_argc = n;
    *out_argv = av;
    return 0;
}

static int parse_find_mode(int argc, char **argv, struct options *opt,
                           char **errmsg) {
    /* find mode defaults: stay GNU find compatible */
    opt->show_hidden = true;
    opt->ignore_enabled = false;
    opt->print_root = true;
    opt->full_path = false;
    opt->color_mode = 2; /* find defaults to no color */
    opt->excludes = xcalloc(1, sizeof(*opt->excludes));
    struct str_vec roots = {0};

    int i = 1;
    while (i < argc) {
        const char *tok = argv[i];
        if (strcmp(tok, "--") == 0) {
            i++;
            continue;
        }
        if (strcmp(tok, "-P") == 0) {
            opt->no_follow = true;
            i++;
            continue;
        }
        if (strcmp(tok, "-H") == 0) {
            opt->follow_cmdline = true;
            i++;
            continue;
        }
        if (strcmp(tok, "-L") == 0) {
            opt->follow = true;
            i++;
            continue;
        }
        if (strcmp(tok, "-files0-from") == 0) {
            if (i + 1 >= argc) {
                *errmsg = fmt_err("option -files0-from requires an argument");
                sv_free(&roots);
                return 1;
            }
            if (!read_files0_roots(argv[i + 1], &roots, errmsg)) {
                sv_free(&roots);
                return 1;
            }
            i += 2;
            continue;
        }
        if (strcmp(tok, "-xdev") == 0 || strcmp(tok, "-mount") == 0 ||
            strcmp(tok, "--one-file-system") == 0) {
            opt->one_file_system = true;
            i++;
            continue;
        }
        if (strcmp(tok, "-depth") == 0) {
            opt->depth_first = true;
            i++;
            continue;
        }
        if (strcmp(tok, "-j") == 0 || strcmp(tok, "--threads") == 0) {
            if (i + 1 >= argc) {
                *errmsg = fmt_err("option %s requires an argument", tok);
                sv_free(&roots);
                return 1;
            }
            uint64_t v;
            if (!parse_u64(argv[i + 1], &v) || v < 1 || v > 1024) {
                *errmsg = fmt_err("invalid thread count: %s", argv[i + 1]);
                sv_free(&roots);
                return 1;
            }
            opt->threads = (int)v;
            i += 2;
            continue;
        }
        if (strncmp(tok, "-j", 2) == 0 && isdigit((unsigned char)tok[2])) {
            uint64_t v;
            if (!parse_u64(tok + 2, &v) || v < 1 || v > 1024) {
                *errmsg = fmt_err("invalid thread count: %s", tok + 2);
                sv_free(&roots);
                return 1;
            }
            opt->threads = (int)v;
            i++;
            continue;
        }
        if (strncmp(tok, "--threads=", 10) == 0) {
            uint64_t v;
            if (!parse_u64(tok + 10, &v) || v < 1 || v > 1024) {
                *errmsg = fmt_err("invalid thread count: %s", tok + 10);
                sv_free(&roots);
                return 1;
            }
            opt->threads = (int)v;
            i++;
            continue;
        }
        if (strcmp(tok, "--hidden") == 0) {
            opt->show_hidden = true;
            i++;
            continue;
        }
        if (strcmp(tok, "--no-hidden") == 0) {
            opt->show_hidden = false;
            i++;
            continue;
        }
        if (strcmp(tok, "--ignore") == 0) {
            opt->ignore_enabled = true;
            i++;
            continue;
        }
        if (strcmp(tok, "--no-ignore") == 0) {
            opt->ignore_enabled = false;
            i++;
            continue;
        }
        if (strcmp(tok, "--stats") == 0) {
            opt->stats = true;
            i++;
            continue;
        }
        if (strcmp(tok, "-q") == 0 || strcmp(tok, "--quiet") == 0) {
            opt->quiet = true;
            i++;
            continue;
        }
        if (strcmp(tok, "--no-require-git") == 0) {
            opt->require_git = false;
            i++;
            continue;
        }
        if (strcmp(tok, "--no-ignore-parent") == 0) {
            opt->ignore_parent = false;
            i++;
            continue;
        }
        if (strcmp(tok, "--no-global-ignore-file") == 0) {
            opt->global_ignore = false;
            i++;
            continue;
        }
        if (strcmp(tok, "--parallel-exec") == 0) {
            opt->parallel_exec = true;
            i++;
            continue;
        }
        if (strcmp(tok, "--list-details") == 0) {
            opt->list_details = true;
            i++;
            continue;
        }
        {
            const char *val = NULL;
            if (long_opt_match(tok, "--ignore-file", &val)) {
                if (val && !*val) {
                    *errmsg = fmt_err("option --ignore-file requires an argument");
                    sv_free(&roots);
                    return 1;
                }
                if (!val) {
                    if (i + 1 >= argc) {
                        *errmsg = fmt_err("option --ignore-file requires an argument");
                        sv_free(&roots);
                        return 1;
                    }
                    val = argv[++i];
                }
                options_add_ignore_file(opt, val);
                opt->ignore_enabled = true;
                i++;
                continue;
            }
            if (long_opt_match(tok, "--color", &val)) {
                if (!val) {
                    if (i + 1 >= argc) {
                        *errmsg = fmt_err("option --color requires an argument");
                        sv_free(&roots);
                        return 1;
                    }
                    val = argv[++i];
                }
                if (!parse_color_mode(val, &opt->color_mode)) {
                    *errmsg = fmt_err("invalid color mode: %s", val);
                    sv_free(&roots);
                    return 1;
                }
                i++;
                continue;
            }
            if (long_opt_match(tok, "--format", &val)) {
                if (val && !*val) {
                    *errmsg = fmt_err("option --format requires an argument");
                    sv_free(&roots);
                    return 1;
                }
                if (!val) {
                    if (i + 1 >= argc) {
                        *errmsg = fmt_err("option --format requires an argument");
                        sv_free(&roots);
                        return 1;
                    }
                    val = argv[++i];
                }
                free(opt->format);
                opt->format = xstrdup(val);
                i++;
                continue;
            }
            if (long_opt_match(tok, "--max-results", &val)) {
                if (!val) {
                    if (i + 1 >= argc) {
                        *errmsg = fmt_err("option --max-results requires an argument");
                        sv_free(&roots);
                        return 1;
                    }
                    val = argv[++i];
                }
                int64_t v;
                if (!parse_i64_arg(val, &v)) {
                    *errmsg = fmt_err("invalid max-results: %s", val);
                    sv_free(&roots);
                    return 1;
                }
                opt->max_results = v;
                i++;
                continue;
            }
            if (long_opt_match(tok, "--batch-size", &val)) {
                if (!val) {
                    if (i + 1 >= argc) {
                        *errmsg = fmt_err("option --batch-size requires an argument");
                        sv_free(&roots);
                        return 1;
                    }
                    val = argv[++i];
                }
                uint64_t v;
                if (!parse_u64(val, &v) || v > UINT32_MAX) {
                    *errmsg = fmt_err("invalid --batch-size: %s", val);
                    sv_free(&roots);
                    return 1;
                }
                opt->batch_size = (uint32_t)v;
                i++;
                continue;
            }
            if (long_opt_match(tok, "--hyperlink", &val) ||
                long_opt_match(tok, "--hyperlinks", &val)) {
                if (!val)
                    opt->hyperlink_mode = 2;
                else if (strcmp(val, "always") == 0)
                    opt->hyperlink_mode = 1;
                else if (strcmp(val, "never") == 0)
                    opt->hyperlink_mode = 0;
                else if (strcmp(val, "auto") == 0)
                    opt->hyperlink_mode = 2;
                else {
                    *errmsg = fmt_err("invalid --hyperlink value: %s", val);
                    sv_free(&roots);
                    return 1;
                }
                i++;
                continue;
            }
        }
        if (tok[0] == '-' || strcmp(tok, "!") == 0 || strcmp(tok, "(") == 0)
            break;
        sv_push(&roots, tok);
        i++;
    }

    struct find_parser fp;
    memset(&fp, 0, sizeof(fp));
    fp.argc = argc;
    fp.argv = argv;
    fp.pos = i;
    fp.opt = opt;
    fp.errmsg = errmsg;

    struct expr *e = NULL;
    if (fp.pos < argc)
        e = fp_parse_expr(&fp);
    else
        e = expr_pred(pred_true());
    if (fp.failed || !e) {
        if (e)
            expr_free(e);
        sv_free(&roots);
        return 1;
    }
    if (fp.pos < argc) {
        *errmsg = fmt_err("unexpected token: %s", argv[fp.pos]);
        expr_free(e);
        sv_free(&roots);
        return 1;
    }
    if (opt->find_has_action && (opt->format || opt->list_details)) {
        *errmsg = fmt_err("--format/--list-details only apply to the implicit "
                          "print and cannot be combined with explicit find actions");
        expr_free(e);
        sv_free(&roots);
        return 1;
    }
    opt->expr = e;
    opt->expr_needs_stat = expr_requires_stat(e);

    if (roots.n == 0)
        sv_push(&roots, ".");
    opt->nroots = roots.n;
    opt->roots = roots.v;
    opt->implicit_root = false;
    return 0;
}

int parse_cli(int argc, char **argv, struct options *opt, char **errmsg) {
    memset(opt, 0, sizeof(*opt));
    *errmsg = NULL;
    opt->require_git = true;
    opt->ignore_parent = true;
    opt->global_ignore = true;
    opt->max_depth = UINT32_MAX;
    opt->min_depth = 0;
    opt->max_results = -1;
    opt->threads = 0;
    opt->color_mode = 0;
    opt->shard_chunk = 16384;
    const char *env_chunk = getenv("FND_SHARD_CHUNK");
    if (env_chunk && *env_chunk) {
        uint64_t v;
        if (parse_u64(env_chunk, &v) && v >= 64 && v <= 1000000)
            opt->shard_chunk = (uint32_t)v;
    }
    const char *env_stats = getenv("FND_STATS");
    if (env_stats && strcmp(env_stats, "1") == 0)
        opt->stats = true;

    /* Help / version anywhere before parsing. */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0)
            break;
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(stdout);
            return 2;
        }
        if (strcmp(argv[i], "-V") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("fnd %s\n", FND_VERSION);
            return 2;
        }
    }

    bool find_mode = true;
    int pargc = 0;
    char **pargv = NULL;
    if (extract_mode(argc, argv, &find_mode, &pargc, &pargv, errmsg) != 0)
        return 1;
    opt->find_mode = find_mode;

    if (!find_mode) {
        opt->show_hidden = false;
        opt->ignore_enabled = true;
        opt->print_root = false;
        struct str_vec roots_out = {0};
        int rc = parse_fd_mode(pargc, pargv, opt, errmsg, &roots_out);
        sv_free(&roots_out);
        free(pargv);
        return rc == 0 ? 0 : 1;
    }

    int rc = parse_find_mode(pargc, pargv, opt, errmsg);
    free(pargv);
    return rc;
}

void free_options(struct options *opt) {
    if (!opt)
        return;
    for (size_t i = 0; i < opt->nroots; i++)
        free(opt->roots[i]);
    free(opt->roots);
    for (size_t i = 0; i < opt->n_ignore_files; i++)
        free(opt->ignore_files[i]);
    free(opt->ignore_files);
    expr_free(opt->expr);
    free(opt->format);
    exec_spec_free(opt->fd_exec);
    exclude_list_free(opt->excludes);
    memset(opt, 0, sizeof(*opt));
}
