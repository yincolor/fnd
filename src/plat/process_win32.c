#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "plat/process.h"
#include "plat/win32_util.h"
#include "util.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <wchar.h>

struct wbuf {
    wchar_t *p;
    size_t len, cap;
};

static bool wb_reserve(struct wbuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap)
        return true;
    size_t nc = b->cap ? b->cap : 128;
    while (nc < b->len + extra + 1)
        nc *= 2;
    wchar_t *np = fnd_realloc(b->p, nc * sizeof(wchar_t));
    if (!np)
        return false;
    b->p = np;
    b->cap = nc;
    return true;
}

static bool wb_append(struct wbuf *b, const wchar_t *s, size_t n) {
    if (!wb_reserve(b, n))
        return false;
    memcpy(b->p + b->len, s, n * sizeof(wchar_t));
    b->len += n;
    b->p[b->len] = L'\0';
    return true;
}

static bool wb_putc(struct wbuf *b, wchar_t c) {
    return wb_append(b, &c, 1);
}

static bool append_quoted(struct wbuf *b, const wchar_t *arg) {
    bool need_quote = (*arg == L'\0');
    for (const wchar_t *p = arg; *p; p++) {
        if (*p == L' ' || *p == L'\t' || *p == L'"') {
            need_quote = true;
            break;
        }
    }
    if (!need_quote)
        return wb_append(b, arg, wcslen(arg));
    if (!wb_putc(b, L'"'))
        return false;
    size_t backslashes = 0;
    for (const wchar_t *p = arg;; p++) {
        if (*p == L'\\') {
            backslashes++;
        } else if (*p == L'"') {
            for (size_t i = 0; i < backslashes * 2 + 1; i++) {
                if (!wb_putc(b, L'\\'))
                    return false;
            }
            if (!wb_putc(b, L'"'))
                return false;
            backslashes = 0;
        } else if (*p == L'\0') {
            for (size_t i = 0; i < backslashes * 2; i++) {
                if (!wb_putc(b, L'\\'))
                    return false;
            }
            break;
        } else {
            for (size_t i = 0; i < backslashes; i++) {
                if (!wb_putc(b, L'\\'))
                    return false;
            }
            backslashes = 0;
            if (!wb_putc(b, *p))
                return false;
        }
    }
    return wb_putc(b, L'"');
}

int fnd_process_start(char *const argv[], const char *chdir_path,
                      struct fnd_process *out) {
    if (!argv || !argv[0]) {
        return EINVAL;
    }
    struct wbuf cmd = {0};
    for (size_t i = 0; argv[i]; i++) {
        wchar_t *w = fnd_utf8_to_wide(argv[i]);
        if (!w) {
            fnd_free(cmd.p);
            return EINVAL;
        }
        bool ok = true;
        if (i > 0)
            ok = wb_putc(&cmd, L' ');
        if (ok)
            ok = append_quoted(&cmd, w);
        fnd_free(w);
        if (!ok) {
            fnd_free(cmd.p);
            return ENOMEM;
        }
    }
    wchar_t *cwd = NULL;
    if (chdir_path && *chdir_path) {
        char *abs = lexical_abs(chdir_path);
        cwd = fnd_utf8_to_wide(abs);
        fnd_free(abs);
        if (!cwd) {
            fnd_free(cmd.p);
            return EINVAL;
        }
        for (wchar_t *p = cwd; *p; p++) {
            if (*p == L'/')
                *p = L'\\';
        }
    }
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);
    BOOL ok = CreateProcessW(NULL, cmd.p, NULL, NULL, FALSE, 0, NULL, cwd,
                             &si, &pi);
    DWORD err = ok ? 0 : GetLastError();
    fnd_free(cwd);
    fnd_free(cmd.p);
    if (!ok)
        return fnd_errno_from_win32(err);
    CloseHandle(pi.hThread);
    out->handle = pi.hProcess;
    return 0;
}

int fnd_process_wait(struct fnd_process *p,
                     bool (*stop_requested)(void *), void *ctx) {
    HANDLE h = (HANDLE)p->handle;
    if (!h)
        return 127;
    bool terminated = false;
    for (;;) {
        if (!terminated && stop_requested && stop_requested(ctx)) {
            TerminateProcess(h, 1);
            terminated = true;
        }
        DWORD wr = WaitForSingleObject(h, 100);
        if (wr == WAIT_OBJECT_0)
            break;
        if (wr == WAIT_FAILED) {
            CloseHandle(h);
            return 127;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(h, &code);
    CloseHandle(h);
    return (int)code;
}
