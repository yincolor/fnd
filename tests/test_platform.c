#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <direct.h>
#else
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif
#include "plat/fs.h"
#include "plat/thread.h"
#include "plat/process.h"
#include "plat/signal.h"
#include "plat/user.h"
#ifdef _WIN32
#include "plat/win32_util.h"
#endif
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <stdint.h>
#include <stdatomic.h>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

static bool make_dir(const char *path) {
#ifdef _WIN32
    wchar_t *w = fnd_utf8_path_to_wide(path);
    if (!w)
        return false;
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD err = ok ? 0 : GetLastError();
    fnd_free(w);
    if (!ok && err != ERROR_ALREADY_EXISTS) {
        errno = fnd_errno_from_win32(err);
        return false;
    }
    return true;
#else
    if (mkdir(path, 0777) == 0)
        return true;
    return errno == EEXIST;
#endif
}

static bool make_symlink(const char *target, const char *linkpath) {
#ifdef _WIN32
    wchar_t *wt = fnd_utf8_path_to_wide(target);
    wchar_t *wl = fnd_utf8_path_to_wide(linkpath);
    if (!wt || !wl) {
        fnd_free(wt);
        fnd_free(wl);
        return false;
    }
    DWORD flags = 0;
#ifdef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
    flags |= SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
#endif
    BOOL ok = CreateSymbolicLinkW(wl, wt, flags);
    fnd_free(wt);
    fnd_free(wl);
    return ok != 0;
#else
    return symlink(target, linkpath) == 0;
#endif
}

static void write_file(const char *path, const void *data, size_t n) {
    fnd_handle h = fnd_file_open(path, FND_OPEN_WRONLY | FND_OPEN_CREAT, 0666);
    CHECK(fnd_handle_valid(h));
    if (fnd_handle_valid(h)) {
        long w = fnd_file_write(h, data, n);
        CHECK(w == (long)n);
        fnd_handle_close(h);
    }
}

static void test_util(void) {
    char *j = path_join("/a/", "b");
    CHECK(strcmp(j, "/a/b") == 0);
    fnd_free(j);
    j = path_join("/", "x");
    CHECK(strcmp(j, "/x") == 0);
    fnd_free(j);
#ifdef _WIN32
    j = path_join("C:/", "x");
    CHECK(strcmp(j, "C:/x") == 0);
    fnd_free(j);
    j = path_join("C:/dir/", "x");
    CHECK(strcmp(j, "C:/dir/x") == 0);
    fnd_free(j);
#endif
    char *ts = path_trim_slashes("/a/b///");
    CHECK(strcmp(ts, "/a/b") == 0);
    fnd_free(ts);
    ts = path_trim_slashes("/");
    CHECK(strcmp(ts, "/") == 0);
    fnd_free(ts);
    CHECK(path_is_abs("/x"));
    CHECK(!path_is_abs("x/y"));
    CHECK(path_is_root("/"));
    CHECK(!path_is_root("/x"));
    CHECK(fnd_strcasecmp("AbC", "aBc") == 0);
    CHECK(fnd_strcasecmp("abc", "abd") < 0);
    char *abs = lexical_abs(".");
    CHECK(abs && path_is_abs(abs));
    fnd_free(abs);

    bool ok = false;
    CHECK(parse_duration_seconds("2h30m", &ok) == 9000 && ok);
    ok = false;
    CHECK(parse_duration_seconds("5", &ok) == 5 && ok);
    int64_t sec = 0;
    long nsec = 0;
    CHECK(parse_date_time("2024-01-02 03:04:05", &sec, &nsec));
    CHECK(parse_date_time("2024-01-02T03:04", &sec, &nsec));
    CHECK(!parse_date_time("2024-13-40", &sec, &nsec));
    CHECK(now_monotonic_ns() > 0);
    CHECK(now_realtime_ns() > 0);
    struct tm tm;
    CHECK(fnd_localtime_r((time_t)1700000000, &tm) != NULL);
    char host[256];
    CHECK(fnd_get_hostname(host, sizeof(host)));
}

static void test_fs(void) {
    fnd_platform_init();
    char *cwd = fnd_getcwd();
    CHECK(cwd != NULL && cwd[0] != '\0');
    char *cwd_abs = lexical_abs(".");
    CHECK(cwd_abs != NULL);
    fnd_free(cwd_abs);
    fnd_free(cwd);

    char rel[128];
#ifdef _WIN32
    unsigned long pid = GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    snprintf(rel, sizeof(rel), "fnd_plat_test_%lu", pid);
    char *root = lexical_abs(rel);
    CHECK(make_dir(root));
    char *sub = path_join(root, "sub");
    char *empty = path_join(root, "empty");
    char *a = path_join(root, "a.txt");
    char *b = path_join(sub, "b.txt");
    CHECK(make_dir(sub));
    CHECK(make_dir(empty));

    write_file(a, "hello", 5);
    write_file(b, "world!", 6);

    struct fnd_stat st;
    CHECK(fnd_stat_path(a, 0, &st) == 0);
    CHECK(st.stx_size == 5);
    CHECK(FND_S_ISREG(st.stx_mode));
    CHECK(fnd_stat_dev(&st) != 0);
    CHECK(fnd_stat_path(root, 0, &st) == 0);
    CHECK(FND_S_ISDIR(st.stx_mode));

    fnd_handle rf = fnd_file_open(a, FND_OPEN_RDONLY, 0);
    CHECK(fnd_handle_valid(rf));
    if (fnd_handle_valid(rf)) {
        char buf[16];
        long n = fnd_file_read(rf, buf, sizeof(buf));
        CHECK(n == 5 && memcmp(buf, "hello", 5) == 0);
        CHECK(fnd_fstat_handle(rf, &st) == 0);
        CHECK(st.stx_size == 5);
        fnd_handle_close(rf);
    }
    fnd_handle missing = fnd_file_open("/fnd/definitely/missing/path", 0, 0);
    CHECK(!fnd_handle_valid(missing));

    fnd_handle dh = fnd_dir_open(root, true);
    CHECK(fnd_handle_valid(dh));
    fnd_handle dh2 = fnd_dir_dup(dh);
    CHECK(fnd_handle_valid(dh2));
    if (fnd_handle_valid(dh)) {
        char raw[64];
        char names[128];
        struct fnd_dirent de[4];
        bool saw_a = false, saw_sub = false, saw_empty = false;
        for (;;) {
            size_t count = 0, used = 0;
            int rc = fnd_dir_read_batch(dh, raw, sizeof(raw), names,
                                        sizeof(names), de, 4, &count, &used);
            CHECK(rc >= 0);
            if (rc == 0)
                break;
            if (count == 0)
                continue;
            for (size_t i = 0; i < count; i++) {
                if (strcmp(de[i].name, "a.txt") == 0) {
                    saw_a = true;
                    CHECK(de[i].d_type == FND_DT_REG);
                } else if (strcmp(de[i].name, "sub") == 0) {
                    saw_sub = true;
                    CHECK(de[i].d_type == FND_DT_DIR);
                } else if (strcmp(de[i].name, "empty") == 0) {
                    saw_empty = true;
                    CHECK(de[i].d_type == FND_DT_DIR);
                }
            }
        }
        CHECK(saw_a && saw_sub && saw_empty);

        fnd_handle ef = fnd_dir_open_at(dh, "empty", true);
        CHECK(fnd_handle_valid(ef));
        if (fnd_handle_valid(ef)) {
            CHECK(fnd_dir_is_empty(ef) == 1);
            fnd_handle_close(ef);
        }
        fnd_handle sf = fnd_dir_open_at(dh, "sub", true);
        CHECK(fnd_handle_valid(sf));
        if (fnd_handle_valid(sf)) {
            CHECK(fnd_dir_is_empty(sf) == 0);
            fnd_handle_close(sf);
        }
        fnd_handle af = fnd_file_open_at(dh, "a.txt", FND_OPEN_RDONLY, 0);
        CHECK(fnd_handle_valid(af));
        if (fnd_handle_valid(af)) {
            char buf[8];
            CHECK(fnd_file_read(af, buf, sizeof(buf)) == 5);
            fnd_handle_close(af);
        }
        CHECK(fnd_stat_at(dh, "sub", FND_STAT_NOFOLLOW, &st) == 0);
        CHECK(FND_S_ISDIR(st.stx_mode));

        char *link = path_join(root, "link.txt");
        if (make_symlink("a.txt", link)) {
            CHECK(fnd_stat_at(dh, "link.txt", FND_STAT_NOFOLLOW, &st) == 0);
            CHECK(FND_S_ISLNK(st.stx_mode));
            char target[256];
            long tl = fnd_readlink_at(dh, "link.txt", target,
                                      sizeof(target) - 1);
            CHECK(tl > 0);
            if (tl > 0) {
                target[tl] = '\0';
                CHECK(strstr(target, "a.txt") != NULL);
            }
            CHECK(fnd_unlink_at(dh, "link.txt") == 0);
        }
        fnd_free(link);
    }
    if (fnd_handle_valid(dh2))
        fnd_handle_close(dh2);
    if (fnd_handle_valid(dh))
        fnd_handle_close(dh);

    CHECK(fnd_unlink_at(FND_AT_FDCWD, b) == 0);
    CHECK(fnd_rmdir(sub) == 0);
    CHECK(fnd_rmdir(empty) == 0);
    CHECK(fnd_unlink_at(FND_AT_FDCWD, a) == 0);
    CHECK(fnd_rmdir(root) == 0);

    fnd_free(root);
    fnd_free(sub);
    fnd_free(empty);
    fnd_free(a);
    fnd_free(b);
}

struct thread_state {
    fnd_mutex_t m;
    fnd_cond_t c;
    int counter;
    bool ready;
};

static void *thread_fn(void *arg) {
    struct thread_state *s = arg;
    fnd_mutex_lock(&s->m);
    s->counter++;
    s->ready = true;
    fnd_cond_signal(&s->c);
    fnd_mutex_unlock(&s->m);
    return NULL;
}

static _Atomic int g_once_count;
static int g_once_plain;

static void once_fn(void) {
    atomic_fetch_add(&g_once_count, 1);
    g_once_plain++;
}

static void test_threads(void) {
    struct thread_state s;
    memset(&s, 0, sizeof(s));
    CHECK(fnd_mutex_init(&s.m) == 0);
    CHECK(fnd_cond_init(&s.c) == 0);
    fnd_thread_t t;
    memset(&t, 0, sizeof(t));
    CHECK(fnd_thread_create(&t, thread_fn, &s) == 0);
    CHECK(fnd_thread_valid(t));
    fnd_mutex_lock(&s.m);
    while (!s.ready)
        fnd_cond_wait(&s.c, &s.m);
    CHECK(s.counter == 1);
    fnd_mutex_unlock(&s.m);
    fnd_thread_join(t, NULL);
    fnd_cond_destroy(&s.c);
    fnd_mutex_destroy(&s.m);

    atomic_init(&g_once_count, 0);
    g_once_plain = 0;
    fnd_once_t once = FND_ONCE_INIT;
    fnd_once(&once, once_fn);
    fnd_once(&once, once_fn);
    CHECK(atomic_load(&g_once_count) == 1);
    CHECK(g_once_plain == 1);
    fnd_yield();
    CHECK(available_cpus() >= 1);
    CHECK(physical_cores() >= 1);
}

static void test_process(void) {
#ifdef _WIN32
    char c0[] = "cmd.exe", c1[] = "/c", c2[] = "exit 7";
    char m0[] = "cmd.exe", m1[] = "/c", m2[] = "echo ok > marker_fnd.txt";
#else
    char c0[] = "/bin/sh", c1[] = "-c", c2[] = "exit 7";
    char m0[] = "/bin/sh", m1[] = "-c", m2[] = "echo ok > marker_fnd.txt";
#endif
    char *argv_exit[] = { c0, c1, c2, NULL };
    struct fnd_process p;
    memset(&p, 0, sizeof(p));
    CHECK(fnd_process_start(argv_exit, NULL, &p) == 0);
    CHECK(fnd_process_wait(&p, NULL, NULL) == 7);

    char *argv_marker[] = { m0, m1, m2, NULL };
#ifdef _WIN32
    unsigned long pid = GetCurrentProcessId();
#else
    unsigned long pid = (unsigned long)getpid();
#endif
    char dname[128];
    snprintf(dname, sizeof(dname), "fnd_proc_test_%lu", pid);
    char *dir = lexical_abs(dname);
    CHECK(make_dir(dir));
    memset(&p, 0, sizeof(p));
    CHECK(fnd_process_start(argv_marker, dir, &p) == 0);
    CHECK(fnd_process_wait(&p, NULL, NULL) == 0);
    char *marker = path_join(dir, "marker_fnd.txt");
    struct fnd_stat st;
    CHECK(fnd_stat_path(marker, 0, &st) == 0 && st.stx_size > 0);
    CHECK(fnd_unlink_at(FND_AT_FDCWD, marker) == 0);
    CHECK(fnd_rmdir(dir) == 0);
    fnd_free(marker);
    fnd_free(dir);

    char bad0[] = "fnd_no_such_executable_xyz";
    char *argv_bad[] = { bad0, NULL };
    memset(&p, 0, sizeof(p));
    CHECK(fnd_process_start(argv_bad, NULL, &p) != 0);
}

static _Atomic int g_sig_hits;
static void sig_cb(int signo) {
    (void)signo;
    atomic_fetch_add(&g_sig_hits, 1);
}

static void test_signal_user(void) {
    atomic_init(&g_sig_hits, 0);
    CHECK(fnd_signal_install(sig_cb) == 0);
    fnd_signal_uninstall();
    fnd_set_sigpipe(false);
    fnd_set_sigpipe(true);

    char buf[64];
    uint32_t id = 0;
    (void)fnd_uid_name(UINT32_MAX, buf, sizeof(buf));
    (void)fnd_gid_name(UINT32_MAX, buf, sizeof(buf));
    CHECK(!fnd_user_uid("fnd_no_such_user_xyz", &id));
    CHECK(!fnd_group_gid("fnd_no_such_group_xyz", &id));
}

#ifdef _WIN32
static void test_win32_util(void) {
    wchar_t *w = fnd_utf8_to_wide("fnd \xE6\xB5\x8B\xE8\xAF\x95");
    CHECK(w != NULL);
    if (w) {
        char *u = fnd_wide_to_utf8(w, -1);
        CHECK(u != NULL);
        if (u)
            CHECK(strcmp(u, "fnd \xE6\xB5\x8B\xE8\xAF\x95") == 0);
        fnd_free(u);
        fnd_free(w);
    }
    wchar_t *wp = fnd_utf8_path_to_wide("C:/fnd dir/a.txt");
    CHECK(wp != NULL);
    if (wp) {
        CHECK(wcsncmp(wp, L"\\\\?\\C:\\", 7) == 0);
        char *up = fnd_wide_path_to_utf8(wp, -1);
        CHECK(up != NULL);
        if (up)
            CHECK(strcmp(up, "C:/fnd dir/a.txt") == 0);
        fnd_free(up);
        fnd_free(wp);
    }
    CHECK(fnd_errno_from_win32(ERROR_FILE_NOT_FOUND) == ENOENT);
    CHECK(fnd_errno_from_win32(ERROR_ACCESS_DENIED) == EACCES);
    CHECK(fnd_errno_from_win32(ERROR_ALREADY_EXISTS) == EEXIST);
    CHECK(fnd_errno_from_win32(ERROR_DIRECTORY) == ENOTDIR);
}
#endif

int main(void) {
    test_util();
    test_fs();
    test_threads();
    test_process();
    test_signal_user();
#ifdef _WIN32
    test_win32_util();
#endif
    if (g_failures) {
        fprintf(stderr, "platform tests: %d/%d checks failed\n",
                g_failures, g_checks);
        return 1;
    }
    printf("platform tests: %d checks passed\n", g_checks);
    return 0;
}
