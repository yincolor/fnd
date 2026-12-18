/* Deterministic property/fuzz smoke tests for parser and matching paths.
   Runs under CTest with ASan/UBSan and TSan builds as well. */
#include "fnd.h"
#include "cli.h"
#include "glob.h"
#include "ignore.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint32_t rnd_u32(void) {
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return (uint32_t)((x * 2685821657736338717ull) >> 32);
}

static size_t rnd_range(size_t lo, size_t hi) {
    return lo + (size_t)(rnd_u32() % (uint32_t)(hi - lo + 1));
}

static void fuzz_glob(void) {
    static const char pchars[] = "abc*?[]!-\\/:";
    static const char schars[] = "abc/:.";
    for (int iter = 0; iter < 4000; iter++) {
        char pat[24], subj[36];
        size_t pl = rnd_range(0, 15);
        for (size_t i = 0; i < pl; i++)
            pat[i] = pchars[rnd_u32() % (sizeof(pchars) - 1)];
        pat[pl] = '\0';
        size_t sl = rnd_range(0, 24);
        for (size_t i = 0; i < sl; i++)
            subj[i] = schars[rnd_u32() % (sizeof(schars) - 1)];
        subj[sl] = '\0';
        bool ci = (rnd_u32() & 1) != 0;
        bool path_mode = (rnd_u32() & 1) != 0;

        struct glob_pat g;
        glob_init(&g, pat, ci, path_mode);
        bool a = glob_match(&g, subj);
        bool b = glob_match_n(&g, subj, sl);
        bool c = glob_match_raw(pat, subj, ci, path_mode);
        if (a != b || a != c) {
            fprintf(stderr, "glob mismatch pat=%s subj=%s ci=%d path=%d: %d/%d/%d\n",
                    pat, subj, ci, path_mode, a, b, c);
            exit(1);
        }
        glob_free(&g);

        /* Literal patterns must match themselves. */
        char lit[16];
        size_t ll = rnd_range(1, 12);
        for (size_t i = 0; i < ll; i++)
            lit[i] = "abcxyz019"[rnd_u32() % 9];
        lit[ll] = '\0';
        struct glob_pat g2;
        glob_init(&g2, lit, false, false);
        if (!glob_match(&g2, lit)) {
            fprintf(stderr, "literal glob failed: %s\n", lit);
            exit(1);
        }
        glob_free(&g2);
    }
}

static void fuzz_cli(void) {
    static const char *pool[] = {
        ".", "sub", "missing", "-H", "-P", "-L", "-I", "-u",
        "--hidden", "--no-ignore", "--no-require-git", "--no-ignore-parent",
        "--no-global-ignore-file", "--stats", "-q", "--quiet",
        "-t", "f", "d", "l", "x", "e", "p", "s",
        "-e", "c", "-E", "*.log", "-g", "*.c", "-F", "keep", "-p", "sub/.*",
        "-S", "+0b", "5c", "-d", "2", "--min-depth", "1",
        "--max-results", "3", "-j", "2", "-j2", "--threads=2",
        "-a", "-0", "-c", "always", "never",
        "--ignore-file", "/nonexistent/ignore",
        "-name", "*.c", "-iname", "*.C", "-type", "f", "-size", "+0c",
        "-maxdepth", "2", "-mindepth", "1", "-empty", "-perm", "644",
        "-mtime", "+1", "-path", "./sub/*", "-regex", ".*\\.c",
        "-not", "!", "-o", "-a", "(", ")",
        "-newer", "x", "-print0", "--"
    };
    const size_t n_pool = sizeof(pool) / sizeof(pool[0]);
    for (int iter = 0; iter < 2500; iter++) {
        int ntok = (int)rnd_range(0, 8);
        char *argv[12];
        argv[0] = (char *)"fnd";
        for (int i = 0; i < ntok; i++)
            argv[i + 1] = (char *)pool[rnd_u32() % n_pool];
        struct options opt;
        char *errmsg = NULL;
        int rc = parse_cli(ntok + 1, argv, &opt, &errmsg);
        if (rc != 0 && rc != 1 && rc != 2) {
            fprintf(stderr, "unexpected parse_cli rc=%d\n", rc);
            exit(1);
        }
        free(errmsg);
        free_options(&opt);
    }
}

static void fuzz_ignore(void) {
    char tmpl[] = "/tmp/fnd_fuzz_ign_XXXXXX";
    char *root = mkdtemp(tmpl);
    if (!root) {
        perror("mkdtemp");
        exit(1);
    }
    int dirfd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) {
        perror("open");
        exit(1);
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/fuzz.ignore", root);
    static const char chars[] = "abcxyz*/?[]!\\# \t\r\n/.-_";
    for (int iter = 0; iter < 400; iter++) {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) {
            perror("open ignore");
            exit(1);
        }
        char buf[256];
        size_t len = rnd_range(0, sizeof(buf) - 1);
        for (size_t i = 0; i < len; i++) {
            if ((rnd_u32() % 97) == 0)
                buf[i] = '\0';
            else
                buf[i] = chars[rnd_u32() % (sizeof(chars) - 1)];
        }
        if (len > 0 && write(fd, buf, len) != (ssize_t)len) {
            perror("write ignore");
            exit(1);
        }
        close(fd);

        char *files[1] = { path };
        struct ignore_config cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.require_git = false;
        cfg.ignore_parent = false;
        cfg.ignore_files = files;
        cfg.n_ignore_files = 1;
        cfg.global_ignore = false;
        bool in_git = false;
        struct ignore_set *prepared = ignore_set_prepare_root(root, &cfg, &in_git);
        bool in_git2 = in_git;
        unsigned mask = (iter % 3 == 0) ? IGN_PRESENT_ALL :
                        (unsigned)(rnd_u32() & IGN_PRESENT_ALL);
        struct ignore_set *local = ignore_set_enter_mask(prepared, root, dirfd,
                                                         &in_git2, &cfg, mask);
        char name[64];
        size_t nl = rnd_range(0, 20);
        for (size_t i = 0; i < nl; i++)
            name[i] = "abcxyz./"[rnd_u32() % 8];
        name[nl] = '\0';
        char full[600];
        snprintf(full, sizeof(full), "%s/%s", root, name);
        (void)ignore_is_ignored(local, full, name, (rnd_u32() & 1) != 0);
        ignore_set_unref(local);
        ignore_set_unref(prepared);
    }
    close(dirfd);
    unlink(path);
    rmdir(root);
}

int main(void) {
    fuzz_glob();
    fuzz_cli();
    fuzz_ignore();
    printf("fuzz smoke tests passed\n");
    return 0;
}
