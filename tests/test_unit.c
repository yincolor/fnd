#include "fnd.h"
#include "util.h"
#include "glob.h"
#include "fastscan.h"
#include "regex.h"
#include "expr.h"
#include "ignore.h"
#include "queue.h"
#include "uring.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>

static int tests_run = 0;

#define CHECK(cond) do { \
    tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_util(void) {
    char *p;
    p = path_join("/a/", "b"); CHECK(strcmp(p, "/a/b") == 0); free(p);
    p = path_join("/", "x"); CHECK(strcmp(p, "/x") == 0); free(p);
    p = path_join("", "x"); CHECK(strcmp(p, "x") == 0); free(p);
    p = path_trim_slashes("/a/b///"); CHECK(strcmp(p, "/a/b") == 0); free(p);
    p = path_trim_slashes("///"); CHECK(strcmp(p, "/") == 0); free(p);
    p = lexical_abs("/a//b/./c/../d/"); CHECK(strcmp(p, "/a/b/d") == 0); free(p);
    p = lexical_abs("/../.."); CHECK(strcmp(p, "/") == 0); free(p);
    CHECK(strcmp(path_basename("/a/b/c"), "c") == 0);
    CHECK(strcmp(path_basename("/"), "") == 0);
    CHECK(physical_cores() >= 1);
    CHECK(available_cpus() >= 1);
    bool ok = false;
    CHECK(parse_duration_seconds("1h30m", &ok) == 5400 && ok);
    CHECK(!parse_duration_seconds("abc", &ok));
    CHECK(!str_no_upper("Abc"));
    CHECK(str_no_upper("abc.123"));
}

static void test_glob(void) {
    CHECK(glob_match_raw("*.c", "a.c", false, false));
    CHECK(!glob_match_raw("*.c", "a.h", false, false));
    CHECK(glob_match_raw("*.c", "A.C", true, false));
    CHECK(glob_match_raw("a?c", "abc", false, false));
    CHECK(glob_match_raw("[a-c]*.txt", "b1.txt", false, false));
    CHECK(glob_match_raw("[!a-c]*.txt", "d1.txt", false, false));
    CHECK(!glob_match_raw("[!a-c]*.txt", "b1.txt", false, false));
    CHECK(glob_match_raw("**/foo", "foo", false, true));
    CHECK(glob_match_raw("**/foo", "a/foo", false, true));
    CHECK(glob_match_raw("**/foo", "a/b/foo", false, true));
    CHECK(glob_match_raw("a/**/z.txt", "a/z.txt", false, true));
    CHECK(glob_match_raw("a/**/z.txt", "a/b/c/z.txt", false, true));
    CHECK(glob_match_raw("a/*/z", "a/b/z", false, true));
    CHECK(!glob_match_raw("a/*/z", "a/b/c/z", false, true));
    CHECK(glob_match_raw("a/**", "a/b/c", false, true));
    CHECK(!glob_match_raw("*", "a/b", false, true));
    CHECK(glob_match_raw("**", "a/b", false, true));
    CHECK(glob_match_raw("a/*/z", "a/b/z", false, true));
    CHECK(!glob_match_raw("a/*/z", "a/b/c/z", false, true));

    struct glob_pat g;
    glob_init(&g, "*", false, true);
    CHECK(g.kind == GLOB_GENERAL);
    CHECK(glob_match(&g, "abc"));
    CHECK(!glob_match(&g, "a/b"));
    glob_free(&g);

    glob_init(&g, "**", false, true);
    CHECK(glob_match(&g, "a/b/c"));
    glob_free(&g);

    glob_init(&g, "*.jpg", true, false);
    CHECK(g.kind == GLOB_SUFFIX);
    CHECK(glob_match(&g, "PHOTO.JPG"));
    CHECK(!glob_match(&g, "photo.png"));
    glob_free(&g);

    glob_init(&g, "foo*", false, false);
    CHECK(g.kind == GLOB_PREFIX);
    CHECK(glob_match(&g, "foobar"));
    CHECK(!glob_match(&g, "barfoo"));
    glob_free(&g);

    glob_init(&g, "*bar*", false, false);
    CHECK(g.kind == GLOB_CONTAINS);
    CHECK(glob_match(&g, "xxbaryy"));
    glob_free(&g);

    glob_init(&g, "exact.txt", false, false);
    CHECK(g.kind == GLOB_EXACT);
    CHECK(glob_match(&g, "exact.txt"));
    glob_free(&g);
}

static void test_regex(void) {
    struct regex_pat r;
    char *err = NULL;
    CHECK(regex_init(&r, "\\.(c|h)$", false, &err));
    CHECK(r.valid);
    struct regex_thread t;
    regex_thread_init(&t);
    CHECK(regex_match(&r, &t, "foo.c", 5));
    CHECK(regex_match(&r, &t, "dir/x.h", 7));
    CHECK(!regex_match(&r, &t, "foo.c.txt", 9));
    regex_thread_free(&t);
    regex_free(&r);

    CHECK(regex_init(&r, "foo", true, &err));
    regex_thread_init(&t);
    CHECK(regex_match(&r, &t, "xxFOOyy", 7));
    regex_thread_free(&t);
    regex_free(&r);

    CHECK(!regex_init(&r, "[", false, &err));
    CHECK(err != NULL);
    free(err);

    /* Conservative mandatory-literal prefilter. */
    CHECK(regex_init(&r, "^src_.*\\.c$", false, &err));
    CHECK(r.pref_lit != NULL && r.pref_len == 4 &&
          memcmp(r.pref_lit, "src_", 4) == 0);
    regex_thread_init(&t);
    CHECK(regex_match(&r, &t, "src_main.c", 10));
    CHECK(!regex_match(&r, &t, "lib_src_main.c", 14));
    CHECK(!regex_match(&r, &t, "src_main.h", 10));
    regex_thread_free(&t);
    regex_free(&r);

    CHECK(regex_init(&r, "foo|bar", false, &err));
    CHECK(r.pref_lit == NULL);
    regex_thread_init(&t);
    CHECK(regex_match(&r, &t, "onlyfoo", 7));
    CHECK(regex_match(&r, &t, "bar", 3));
    CHECK(!regex_match(&r, &t, "baz", 3));
    regex_thread_free(&t);
    regex_free(&r);

    CHECK(regex_init(&r, "fo?o", false, &err));
    CHECK(r.pref_lit != NULL && r.pref_len == 1 && r.pref_lit[0] == 'f');
    regex_thread_init(&t);
    CHECK(regex_match(&r, &t, "fo", 2));
    CHECK(regex_match(&r, &t, "foo", 3));
    CHECK(!regex_match(&r, &t, "bar", 3));
    regex_thread_free(&t);
    regex_free(&r);

    CHECK(regex_init(&r, "\\.txt$", false, &err));
    CHECK(r.pref_lit != NULL && r.pref_len == 4 &&
          memcmp(r.pref_lit, ".txt", 4) == 0);
    regex_free(&r);

    CHECK(regex_init(&r, "foo(barbaz)?", false, &err));
    CHECK(r.pref_lit != NULL && r.pref_len == 3 &&
          memcmp(r.pref_lit, "foo", 3) == 0);
    regex_free(&r);

    CHECK(regex_init(&r, "[a-c]foo", false, &err));
    CHECK(r.pref_lit == NULL);
    regex_free(&r);

    CHECK(regex_init(&r, "foo", true, &err));
    CHECK(r.pref_lit != NULL && r.pref_ci);
    regex_thread_init(&t);
    CHECK(regex_match(&r, &t, "xxFOOyy", 7));
    CHECK(!regex_match(&r, &t, "xxFO", 4));
    regex_thread_free(&t);
    regex_free(&r);
}

static bool ref_contains_exact(const char *hay, size_t hlen,
                               const char *needle, size_t nlen) {
    if (nlen == 0)
        return true;
    if (nlen > hlen)
        return false;
    for (size_t i = 0; i + nlen <= hlen; i++)
        if (memcmp(hay + i, needle, nlen) == 0)
            return true;
    return false;
}

static bool ref_contains_ci(const char *hay, size_t hlen,
                            const char *needle, size_t nlen) {
    if (nlen == 0)
        return true;
    if (nlen > hlen)
        return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        bool ok = true;
        for (size_t j = 0; j < nlen; j++) {
            unsigned char a = (unsigned char)hay[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
            if (a != b) { ok = false; break; }
        }
        if (ok)
            return true;
    }
    return false;
}

static void test_fastscan(void) {
    char hay[128];
    for (size_t i = 0; i < sizeof(hay); i++)
        hay[i] = (char)('a' + (i % 23));
    const char *needles[] = {
        "", "a", "z", "abc", "XYZ", "needle-not-here",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "abcdefghijklmnopqrstuvwxyz",
    };
    for (size_t ni = 0; ni < sizeof(needles) / sizeof(needles[0]); ni++) {
        const char *needle = needles[ni];
        size_t nlen = strlen(needle);
        for (size_t start = 0; start < 96; start += 7) {
            size_t maxlen = nlen ? nlen : 1;
            if (start + maxlen > sizeof(hay))
                continue;
            memcpy(hay + start, needle, nlen);
            for (size_t i = 0; i < sizeof(hay); i++)
                if (hay[i] >= 'A' && hay[i] <= 'Z')
                    hay[i] = (char)(hay[i] + 32);
            if (nlen) {
                /* Make one occurrence uppercase to exercise case folding. */
                for (size_t j = 0; j < nlen; j++)
                    if (hay[start + j] >= 'a' && hay[start + j] <= 'z')
                        hay[start + j] = (char)(hay[start + j] - 32);
            }
            bool has = fnd_contains(hay, sizeof(hay), needle, nlen);
            bool has_ci = fnd_contains_ci(hay, sizeof(hay), needle, nlen);
            bool ref_exact = ref_contains_exact(hay, sizeof(hay), needle, nlen);
            bool ref = ref_contains_ci(hay, sizeof(hay), needle, nlen);
            CHECK(has == ref_exact);
            CHECK(has_ci == ref);
            if (nlen == 0)
                CHECK(has && has_ci);
            else
                CHECK(has_ci);
            for (size_t j = 0; j < nlen; j++)
                hay[start + j] = (char)('0' + (int)(j % 10));
        }
    }
    for (size_t n = 0; n < 40; n++) {
        char a[40], b[40];
        for (size_t i = 0; i < n; i++) {
            a[i] = (char)('A' + (int)(i % 26));
            b[i] = (char)('a' + (int)(i % 26));
        }
        CHECK(fnd_eq_ci(a, b, n));
        if (n >= 2) {
            b[n / 2] = '!';
            CHECK(!fnd_eq_ci(a, b, n));
        }
    }
    CHECK(fnd_contains("xxAbCyy", 7, "abc", 3) == false);
    CHECK(fnd_contains_ci("xxAbCyy", 7, "abc", 3) == true);
    CHECK(!fnd_contains_ci("xxAbCyy", 7, "abd", 3));
    const char *name = fnd_simd_name();
    CHECK(strcmp(name, "avx2") == 0 || strcmp(name, "scalar") == 0);
}

static struct eval_ctx make_name_ctx(const char *name, const char *path, unsigned kind) {
    struct eval_ctx e;
    memset(&e, 0, sizeof(e));
    e.name = name;
    e.name_len = strlen(name);
    e.path = path;
    e.path_len = strlen(path);
    e.kind = kind;
    return e;
}

static void test_expr(void) {
    struct expr *e1 = expr_pred(pred_glob(PRED_GLOB_BASENAME, "*.c", false, false));
    struct expr *e2 = expr_pred(pred_glob(PRED_GLOB_BASENAME, "*.h", false, false));
    struct expr **or_kids = xmalloc(2 * sizeof(*or_kids));
    or_kids[0] = e1;
    or_kids[1] = e2;
    struct expr *or_e = expr_or(or_kids, 2);
    struct expr *type_e = expr_pred(pred_type(KIND_BIT(KIND_FILE), false, false));
    struct expr *not_e = expr_not(expr_pred(pred_glob(PRED_GLOB_BASENAME, "skip*", false, false)));
    struct expr **and_kids = xmalloc(3 * sizeof(*and_kids));
    and_kids[0] = or_e;
    and_kids[1] = type_e;
    and_kids[2] = not_e;
    struct expr *all = expr_and(and_kids, 3);
    CHECK(expr_cost(all) > 0);

    struct eval_ctx e = make_name_ctx("a.c", "./a.c", KIND_FILE);
    CHECK(expr_eval(all, &e));
    e = make_name_ctx("b.h", "./b.h", KIND_FILE);
    CHECK(expr_eval(all, &e));
    e = make_name_ctx("skip.c", "./skip.c", KIND_FILE);
    CHECK(!expr_eval(all, &e));
    e = make_name_ctx("a.c", "./a.c", KIND_DIR);
    CHECK(!expr_eval(all, &e));
    expr_free(all);

    /* Extension set */
    struct pred *ep = pred_new(PRED_EXT_SET);
    ep->u.exts.n = 2;
    ep->u.exts.exts = xmalloc(2 * sizeof(char *));
    ep->u.exts.exts[0] = xstrdup("c");
    ep->u.exts.exts[1] = xstrdup("gz");
    ep->u.exts.ci = true;
    struct expr *ee = expr_pred(ep);
    e = make_name_ctx("a.tar.GZ", "./a.tar.GZ", KIND_FILE);
    CHECK(expr_eval(ee, &e));
    e = make_name_ctx("a.txt", "./a.txt", KIND_FILE);
    CHECK(!expr_eval(ee, &e));
    e = make_name_ctx(".bashrc", "./.bashrc", KIND_FILE);
    CHECK(!expr_eval(ee, &e));
    expr_free(ee);

    /* Size predicate against a real temp file */
    char tmpl[] = "/tmp/fnd_unit_size_XXXXXX";
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0);
    CHECK(write(fd, "12345", 5) == 5);
    close(fd);
    struct expr *se = expr_pred(pred_size(CMP_EQ, 5, 1, false));
    e = make_name_ctx("x", "x", KIND_FILE);
    e.fs_path = tmpl;
    e.fs_path_len = strlen(tmpl);
    e.use_path_stat = true;
    e.stat_flags = AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT;
    CHECK(expr_eval(se, &e));
    unlink(tmpl);
    expr_free(se);
}

static void test_ignore(void) {
    char tmpl[] = "/tmp/fnd_unit_ign_XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    char path[512];
    snprintf(path, sizeof(path), "%s/a", dir);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/a/b", dir);
    mkdir(path, 0755);

    snprintf(path, sizeof(path), "%s/.gitignore", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("# comment\n*.log\n!keep.log\n/subonly\ndir/\n**/foo\na/**/z.txt\n", f);
    fclose(f);

    int dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    CHECK(dirfd >= 0);
    bool in_git = true;
    struct ignore_config cfg = { .require_git = true, .ignore_parent = false };
    struct ignore_set *set = ignore_set_enter(NULL, dir, dirfd, &in_git, &cfg);
    CHECK(set != NULL);

    char fp[512];
    snprintf(fp, sizeof(fp), "%s/x.log", dir);
    CHECK(ignore_is_ignored(set, fp, "x.log", false));
    snprintf(fp, sizeof(fp), "%s/keep.log", dir);
    CHECK(!ignore_is_ignored(set, fp, "keep.log", false));
    snprintf(fp, sizeof(fp), "%s/subonly", dir);
    CHECK(ignore_is_ignored(set, fp, "subonly", false));
    snprintf(fp, sizeof(fp), "%s/a/subonly", dir);
    CHECK(!ignore_is_ignored(set, fp, "subonly", false));
    snprintf(fp, sizeof(fp), "%s/dir", dir);
    CHECK(ignore_is_ignored(set, fp, "dir", true));
    CHECK(!ignore_is_ignored(set, fp, "dir", false));
    snprintf(fp, sizeof(fp), "%s/a/dir", dir);
    CHECK(ignore_is_ignored(set, fp, "dir", true));
    snprintf(fp, sizeof(fp), "%s/foo", dir);
    CHECK(ignore_is_ignored(set, fp, "foo", false));
    snprintf(fp, sizeof(fp), "%s/a/b/foo", dir);
    CHECK(ignore_is_ignored(set, fp, "foo", false));
    snprintf(fp, sizeof(fp), "%s/a/z.txt", dir);
    CHECK(ignore_is_ignored(set, fp, "z.txt", false));
    snprintf(fp, sizeof(fp), "%s/a/b/z.txt", dir);
    CHECK(ignore_is_ignored(set, fp, "z.txt", false));

    ignore_set_unref(set);
    close(dirfd);
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    int rm_rc = system(cmd);
    CHECK(rm_rc == 0);
}

static void test_queue_single(void) {
    struct ws_deque q;
    ws_init(&q, 8);
    struct work_item items[8];
    memset(items, 0, sizeof(items));
    for (int i = 0; i < 8; i++) {
        items[i].root_idx = i;
        CHECK(ws_push(&q, &items[i]));
    }
    struct work_item extra;
    memset(&extra, 0, sizeof(extra));
    extra.root_idx = 99;
    CHECK(!ws_push(&q, &extra));
    struct work_item *out = NULL;
    for (int i = 7; i >= 0; i--) {
        CHECK(ws_pop(&q, &out));
        CHECK(out == &items[i]);
        CHECK(out->root_idx == i);
    }
    CHECK(!ws_pop(&q, &out));

    ws_destroy(&q);
    ws_init(&q, 128);
    struct work_item items100[100];
    memset(items100, 0, sizeof(items100));
    for (int i = 0; i < 100; i++) {
        items100[i].root_idx = i;
        CHECK(ws_push(&q, &items100[i]));
    }
    struct work_item *buf[16];
    size_t got = ws_steal_batch(&q, buf, 16);
    CHECK(got == 16);
    for (size_t i = 0; i < got; i++)
        CHECK(buf[i]->root_idx == (int)i);
    size_t total = got;
    while ((got = ws_steal_batch(&q, buf, 16)) > 0)
        total += got;
    CHECK(total == 100);
    CHECK(!ws_pop(&q, &out));
    ws_destroy(&q);
}

#define QTOTAL 5000
#define QTHREADS 3
struct qtest_state {
    struct ws_deque *q;
    _Atomic int *seen;
    _Atomic int count;
    atomic_int errors;
};

static void *qtest_thread(void *arg) {
    struct qtest_state *st = arg;
    struct work_item *buf[7];
    for (;;) {
        size_t n = ws_steal_batch(st->q, buf, 7);
        if (n == 0)
            break;
        for (size_t i = 0; i < n; i++) {
            int idx = buf[i]->root_idx;
            if (idx < 0 || idx >= QTOTAL) {
                atomic_fetch_add(&st->errors, 1);
                continue;
            }
            int old = atomic_fetch_add(&st->seen[idx], 1);
            if (old != 0)
                atomic_fetch_add(&st->errors, 1);
            atomic_fetch_add(&st->count, 1);
        }
    }
    return NULL;
}

static void test_queue_steal_mt(void) {
    struct ws_deque q;
    ws_init(&q, 8192);
    struct work_item *items = xcalloc(QTOTAL, sizeof(*items));
    for (int i = 0; i < QTOTAL; i++) {
        items[i].root_idx = i;
        CHECK(ws_push(&q, &items[i]));
    }
    _Atomic int *seen = xcalloc(QTOTAL, sizeof(*seen));
    for (int i = 0; i < QTOTAL; i++)
        atomic_init(&seen[i], 0);
    struct qtest_state st;
    st.q = &q;
    st.seen = seen;
    atomic_init(&st.count, 0);
    atomic_init(&st.errors, 0);
    pthread_t th[QTHREADS];
    for (int i = 0; i < QTHREADS; i++)
        pthread_create(&th[i], NULL, qtest_thread, &st);
    for (int i = 0; i < QTHREADS; i++)
        pthread_join(th[i], NULL);
    CHECK(atomic_load(&st.count) == QTOTAL);
    CHECK(atomic_load(&st.errors) == 0);
    for (int i = 0; i < QTOTAL; i++)
        CHECK(atomic_load(&seen[i]) == 1);
    free(seen);
    free(items);
    ws_destroy(&q);
}

#define QSTRESS_N 20000
#define QSTRESS_CAP 128
struct qstress_state {
    struct ws_deque q;
    _Atomic int *seen;
    atomic_long total;
    atomic_int errors;
    atomic_int done;
    struct work_item *items;
};

static void qstress_record(struct qstress_state *st, struct work_item *it) {
    int idx = it->root_idx;
    if (idx < 0 || idx >= QSTRESS_N) {
        atomic_fetch_add(&st->errors, 1);
        return;
    }
    int old = atomic_fetch_add(&st->seen[idx], 1);
    if (old != 0)
        atomic_fetch_add(&st->errors, 1);
    atomic_fetch_add(&st->total, 1);
}

static void *qstress_owner(void *arg) {
    struct qstress_state *st = arg;
    for (int i = 0; i < QSTRESS_N; i++) {
        while (!ws_push(&st->q, &st->items[i])) {
            struct work_item *x = NULL;
            if (ws_pop(&st->q, &x))
                qstress_record(st, x);
            else
                sched_yield();
        }
    }
    struct work_item *x = NULL;
    while (ws_pop(&st->q, &x))
        qstress_record(st, x);
    atomic_store(&st->done, 1);
    return NULL;
}

struct qstress_thief_arg {
    struct qstress_state *st;
    size_t max_batch;
};

static void *qstress_thief(void *arg) {
    struct qstress_thief_arg *ta = arg;
    struct qstress_state *st = ta->st;
    struct work_item *buf[16];
    for (;;) {
        bool done = atomic_load(&st->done) != 0;
        size_t n = ws_steal_batch(&st->q, buf, ta->max_batch);
        for (size_t i = 0; i < n; i++)
            qstress_record(st, buf[i]);
        if (n == 0) {
            if (done)
                break;
            sched_yield();
        }
    }
    return NULL;
}

static void test_queue_owner_stress(void) {
    struct qstress_state st;
    ws_init(&st.q, QSTRESS_CAP);
    st.items = xcalloc(QSTRESS_N, sizeof(*st.items));
    for (int i = 0; i < QSTRESS_N; i++)
        st.items[i].root_idx = i;
    _Atomic int *seen = xcalloc(QSTRESS_N, sizeof(*seen));
    for (int i = 0; i < QSTRESS_N; i++)
        atomic_init(&seen[i], 0);
    st.seen = seen;
    atomic_init(&st.total, 0);
    atomic_init(&st.errors, 0);
    atomic_init(&st.done, 0);
    pthread_t owner, th[3];
    struct qstress_thief_arg args[3] = {
        { &st, 3 }, { &st, 7 }, { &st, 16 }
    };
    CHECK(pthread_create(&owner, NULL, qstress_owner, &st) == 0);
    for (int i = 0; i < 3; i++)
        CHECK(pthread_create(&th[i], NULL, qstress_thief, &args[i]) == 0);
    pthread_join(owner, NULL);
    for (int i = 0; i < 3; i++)
        pthread_join(th[i], NULL);
    CHECK(atomic_load(&st.total) == QSTRESS_N);
    CHECK(atomic_load(&st.errors) == 0);
    for (int i = 0; i < QSTRESS_N; i++)
        CHECK(atomic_load(&seen[i]) == 1);
    free(seen);
    free(st.items);
    ws_destroy(&st.q);
}

static void test_uring(void) {
    char tmpl[] = "/tmp/fnd_unit_uring_XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);
    char names_buf[20][16];
    const char *names[20];
    char paths[20][512];
    for (int i = 0; i < 20; i++) {
        snprintf(names_buf[i], sizeof(names_buf[i]), "f%d", i);
        names[i] = names_buf[i];
        snprintf(paths[i], sizeof(paths[i]), "%s/%s", dir, names_buf[i]);
        int fd = open(paths[i], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        CHECK(fd >= 0);
        char data[20];
        memset(data, 'x', (size_t)i);
        if (i > 0)
            CHECK(write(fd, data, (size_t)i) == i);
        close(fd);
    }
    int dirfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    CHECK(dirfd >= 0);

    unsetenv("FND_NO_URING");
    setenv("FND_URING_DEPTH", "8", 1);
    struct uring_global g;
    uring_global_init(&g);
    CHECK(g.depth == 8);
    CHECK(!atomic_load(&g.statx_ok)); /* probe is lazy */
    struct uring_worker w;
    memset(&w, 0, sizeof(w));
    bool uring_ok = uring_worker_init(&w, &g);
    if (uring_ok) {
        CHECK(atomic_load(&g.statx_ok));
        struct fnd_stat out[20];
        int errs[20];
        struct worker_stats st;
        memset(&st, 0, sizeof(st));
        int rc = uring_batch_statx(&w, &g, dirfd, names, 20,
                                   FND_STAT_NOFOLLOW | FND_STAT_NO_AUTOMOUNT,
                                   out, errs, &st);
        CHECK(rc == 0);
        CHECK(st.uring_fallbacks == 0);
        CHECK(st.statx_uring_requests == 20);
        CHECK(st.statx_uring_batches >= 3);
        for (int i = 0; i < 20; i++) {
            CHECK(errs[i] == 0);
            CHECK(out[i].stx_size == (uint64_t)i);
        }
        uring_worker_exit(&w);

        /* An invalid statx flag must trigger the unsupported fallback path. */
        struct uring_global g2;
        uring_global_init(&g2);
        struct uring_worker w2;
        memset(&w2, 0, sizeof(w2));
        CHECK(uring_worker_init(&w2, &g2));
        CHECK(atomic_load(&g2.statx_ok));
        struct worker_stats st2;
        memset(&st2, 0, sizeof(st2));
        rc = uring_batch_statx(&w2, &g2, dirfd, names, 3, 0x40000000,
                               out, errs, &st2);
        CHECK(rc == -1);
        CHECK(!atomic_load(&g2.statx_ok));
        CHECK(st2.uring_fallbacks > 0);
        uring_worker_exit(&w2);
    } else {
        printf("note: io_uring statx unavailable; skipping batch assertions\n");
    }

    setenv("FND_NO_URING", "1", 1);
    struct uring_global g3;
    uring_global_init(&g3);
    CHECK(atomic_load(&g3.disabled));
    CHECK(!atomic_load(&g3.statx_ok));
    struct uring_worker w3;
    memset(&w3, 0, sizeof(w3));
    CHECK(!uring_worker_init(&w3, &g3));
    struct fnd_stat out3[1];
    int errs3[1];
    struct worker_stats st3;
    memset(&st3, 0, sizeof(st3));
    int rc3 = uring_batch_statx(&w3, &g3, dirfd, names, 1, 0,
                                out3, errs3, &st3);
    CHECK(rc3 == -1);
    unsetenv("FND_NO_URING");
    unsetenv("FND_URING_DEPTH");

    close(dirfd);
    for (int i = 0; i < 20; i++)
        unlink(paths[i]);
    rmdir(dir);
}

int main(void) {
    test_util();
    test_glob();
    test_fastscan();
    test_regex();
    test_expr();
    test_ignore();
    test_queue_single();
    test_queue_steal_mt();
    test_queue_owner_stress();
    test_uring();
    printf("unit tests passed: %d checks\n", tests_run);
    return 0;
}
