#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "plat/win32_util.h"
#include "util.h"
#include <windows.h>
#include <wctype.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdbool.h>

wchar_t *fnd_utf8_to_wide(const char *s) {
    if (!s)
        return NULL;
    int len = (int)strlen(s);
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, len,
                                   NULL, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (need <= 0 && len > 0) {
        /* Fall back to the ANSI code page for non-UTF-8 environment values. */
        cp = CP_ACP;
        flags = 0;
        need = MultiByteToWideChar(cp, flags, s, len, NULL, 0);
    }
    if (need < 0)
        return NULL;
    wchar_t *out = fnd_malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (!out)
        return NULL;
    if (need > 0) {
        MultiByteToWideChar(cp, flags, s, len, out, need);
    }
    out[need] = L'\0';
    return out;
}

char *fnd_wide_to_utf8(const wchar_t *w, int wlen) {
    if (!w) {
        wlen = 0;
        w = L"";
    }
    int len = (wlen < 0) ? (int)wcslen(w) : wlen;
    if (len == 0) {
        char *empty = fnd_malloc(1);
        if (empty)
            empty[0] = '\0';
        return empty;
    }
    int need = WideCharToMultiByte(CP_UTF8, 0, w, len, NULL, 0, NULL, NULL);
    if (need <= 0)
        return NULL;
    char *out = fnd_malloc((size_t)need + 1);
    if (!out)
        return NULL;
    WideCharToMultiByte(CP_UTF8, 0, w, len, out, need, NULL, NULL);
    out[need] = '\0';
    return out;
}

wchar_t *fnd_utf8_path_to_wide(const char *s) {
    wchar_t *w = fnd_utf8_to_wide(s);
    if (!w)
        return NULL;
    for (wchar_t *p = w; *p; p++) {
        if (*p == L'/')
            *p = L'\\';
    }
    size_t len = wcslen(w);
    bool already = len >= 4 && w[0] == L'\\' && w[1] == L'\\' &&
                   (w[2] == L'?' || w[2] == L'.');
    if (already)
        return w;
    bool drive_abs = len >= 3 && iswalpha(w[0]) && w[1] == L':' &&
                     w[2] == L'\\';
    bool unc = len >= 2 && w[0] == L'\\' && w[1] == L'\\';
    if (drive_abs) {
        static const wchar_t prefix[] = L"\\\\?\\";
        size_t plen = 4;
        wchar_t *out = fnd_malloc((plen + len + 1) * sizeof(wchar_t));
        if (!out) {
            fnd_free(w);
            return NULL;
        }
        memcpy(out, prefix, plen * sizeof(wchar_t));
        memcpy(out + plen, w, (len + 1) * sizeof(wchar_t));
        fnd_free(w);
        return out;
    }
    if (unc) {
        static const wchar_t prefix[] = L"\\\\?\\UNC\\";
        size_t plen = 8;
        size_t rest = len - 2;
        wchar_t *out = fnd_malloc((plen + rest + 1) * sizeof(wchar_t));
        if (!out) {
            fnd_free(w);
            return NULL;
        }
        memcpy(out, prefix, plen * sizeof(wchar_t));
        memcpy(out + plen, w + 2, (rest + 1) * sizeof(wchar_t));
        fnd_free(w);
        return out;
    }
    return w;
}

char *fnd_wide_path_to_utf8(const wchar_t *w, int wlen) {
    char *s = fnd_wide_to_utf8(w, wlen);
    if (!s)
        return NULL;
    for (char *p = s; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }
    if (strncmp(s, "//?/UNC/", 8) == 0) {
        memmove(s + 2, s + 8, strlen(s + 8) + 1);
        s[0] = '/';
        s[1] = '/';
    } else if (strncmp(s, "//?/", 4) == 0) {
        memmove(s, s + 4, strlen(s + 4) + 1);
    }
    return s;
}

int fnd_errno_from_win32(unsigned long err) {
    switch (err) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        return ENOENT;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return EACCES;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return EEXIST;
    case ERROR_DIRECTORY:
        return ENOTDIR;
    case ERROR_DIR_NOT_EMPTY:
#ifdef ENOTEMPTY
        return ENOTEMPTY;
#else
        return EEXIST;
#endif
    case ERROR_TOO_MANY_OPEN_FILES:
        return EMFILE;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return ENOMEM;
    case ERROR_INVALID_HANDLE:
        return EBADF;
    case ERROR_INVALID_PARAMETER:
        return EINVAL;
    case ERROR_FILENAME_EXCED_RANGE:
        return ENAMETOOLONG;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
        return EPIPE;
#ifdef ERROR_CANT_RESOLVE_FILENAME
    case ERROR_CANT_RESOLVE_FILENAME:
        return ELOOP;
#endif
    default:
        return EIO;
    }
}
