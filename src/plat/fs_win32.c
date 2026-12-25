#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "plat/fs.h"
#include "plat/win32_util.h"
#include "util.h"
#include <windows.h>
#include <winioctl.h>
#include <io.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <limits.h>

struct fnd_handle_s {
    HANDLE h;
    char *path;
    bool owns;
    bool is_dir;
    bool iter_started;
    bool iter_done;
    bool have_pending;
    HANDLE find;
    WIN32_FIND_DATAW find_data;
};

static struct fnd_handle_s *h_alloc(HANDLE h, const char *path, bool owns) {
    struct fnd_handle_s *fh = xcalloc(1, sizeof(*fh));
    fh->h = h;
    fh->path = path ? xstrdup(path) : NULL;
    fh->owns = owns;
    fh->find = INVALID_HANDLE_VALUE;
    return fh;
}

fnd_handle fnd_file_open(const char *path, int flags, int mode) {
    (void)mode;
    wchar_t *wpath = fnd_utf8_path_to_wide(path);
    if (!wpath) {
        errno = EINVAL;
        return FND_INVALID_HANDLE;
    }
    DWORD access;
    if (flags & FND_OPEN_APPEND)
        access = FILE_APPEND_DATA | SYNCHRONIZE;
    else if (flags & FND_OPEN_WRONLY)
        access = GENERIC_WRITE | SYNCHRONIZE;
    else
        access = GENERIC_READ | SYNCHRONIZE;
    DWORD disp = (flags & FND_OPEN_CREAT) ? OPEN_ALWAYS : OPEN_EXISTING;
    HANDLE h = CreateFileW(wpath, access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, disp, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
    fnd_free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        errno = fnd_errno_from_win32(err);
        return FND_INVALID_HANDLE;
    }
    return h_alloc(h, path, true);
}

fnd_handle fnd_file_open_at(fnd_handle dir, const char *name, int flags,
                            int mode) {
    if (dir == FND_AT_FDCWD)
        return fnd_file_open(name, flags, mode);
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return FND_INVALID_HANDLE;
    }
    char *full = path_join(dir->path, name);
    fnd_handle h = fnd_file_open(full, flags, mode);
    fnd_free(full);
    return h;
}

static fnd_handle dir_open_impl(const char *path, bool follow) {
    wchar_t *wpath = fnd_utf8_path_to_wide(path);
    if (!wpath) {
        errno = EINVAL;
        return FND_INVALID_HANDLE;
    }
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
    if (!follow)
        flags |= FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE h = CreateFileW(wpath,
                           FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, flags, NULL);
    DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
    fnd_free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        errno = fnd_errno_from_win32(err);
        return FND_INVALID_HANDLE;
    }
    fnd_handle fh = h_alloc(h, path, true);
    fh->is_dir = true;
    return fh;
}

fnd_handle fnd_dir_open(const char *path, bool follow) {
    return dir_open_impl(path, follow);
}

fnd_handle fnd_dir_open_at(fnd_handle dir, const char *name, bool follow) {
    if (dir == FND_AT_FDCWD)
        return dir_open_impl(name, follow);
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return FND_INVALID_HANDLE;
    }
    char *full = path_join(dir->path, name);
    fnd_handle h = dir_open_impl(full, follow);
    fnd_free(full);
    return h;
}

fnd_handle fnd_dir_dup(fnd_handle dir) {
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return FND_INVALID_HANDLE;
    }
    HANDLE nh = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), dir->h, GetCurrentProcess(),
                         &nh, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        errno = fnd_errno_from_win32(GetLastError());
        return FND_INVALID_HANDLE;
    }
    fnd_handle fh = h_alloc(nh, dir->path, true);
    fh->is_dir = dir->is_dir;
    return fh;
}

void fnd_handle_close(fnd_handle h) {
    if (!h || h == FND_AT_FDCWD)
        return;
    if (h->find != INVALID_HANDLE_VALUE && h->find != NULL)
        FindClose(h->find);
    if (h->owns && h->h != INVALID_HANDLE_VALUE && h->h != NULL)
        CloseHandle(h->h);
    fnd_free(h->path);
    fnd_free(h);
}

fnd_handle fnd_stdin_handle(void) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    return h_alloc(h, NULL, false);
}

long fnd_file_read(fnd_handle h, void *buf, size_t n) {
    if (!h || h == FND_AT_FDCWD || h->h == INVALID_HANDLE_VALUE ||
        h->h == NULL) {
        errno = EBADF;
        return -1;
    }
    DWORD want = (n > (size_t)ULONG_MAX) ? ULONG_MAX : (DWORD)n;
    DWORD got = 0;
    if (!ReadFile(h->h, buf, want, &got, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE)
            return 0;
        errno = fnd_errno_from_win32(e);
        return -1;
    }
    return (long)got;
}

long fnd_file_write(fnd_handle h, const void *buf, size_t n) {
    if (!h || h == FND_AT_FDCWD || h->h == INVALID_HANDLE_VALUE ||
        h->h == NULL) {
        errno = EBADF;
        return -1;
    }
    DWORD want = (n > (size_t)ULONG_MAX) ? ULONG_MAX : (DWORD)n;
    DWORD wrote = 0;
    if (!WriteFile(h->h, buf, want, &wrote, NULL)) {
        errno = fnd_errno_from_win32(GetLastError());
        return -1;
    }
    return (long)wrote;
}

long fnd_stdout_write(const void *buf, size_t n) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == INVALID_HANDLE_VALUE || h == NULL) {
        errno = EBADF;
        return -1;
    }
    DWORD want = (n > (size_t)ULONG_MAX) ? ULONG_MAX : (DWORD)n;
    DWORD wrote = 0;
    if (!WriteFile(h, buf, want, &wrote, NULL)) {
        errno = fnd_errno_from_win32(GetLastError());
        return -1;
    }
    return (long)wrote;
}

bool fnd_stdout_is_tty(void) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    return h != INVALID_HANDLE_VALUE && h != NULL &&
           GetConsoleMode(h, &mode) != 0;
}

int fnd_dir_read_batch(fnd_handle dir,
                       char *raw_buf, size_t raw_cap,
                       char *name_buf, size_t name_cap,
                       struct fnd_dirent *out, size_t out_cap,
                       size_t *count_out, size_t *raw_used) {
    (void)raw_buf;
    (void)raw_cap;
    *count_out = 0;
    if (raw_used)
        *raw_used = 0;
    if (!dir || dir == FND_AT_FDCWD) {
        errno = EBADF;
        return -1;
    }
    if (!name_buf || name_cap == 0 || out_cap == 0) {
        errno = ENOMEM;
        return -1;
    }
    if (!dir->iter_started) {
        dir->iter_started = true;
        char *pattern = path_join(dir->path, "*");
        wchar_t *wp = fnd_utf8_path_to_wide(pattern);
        fnd_free(pattern);
        if (!wp) {
            errno = EINVAL;
            return -1;
        }
        dir->find = FindFirstFileExW(wp, FindExInfoBasic, &dir->find_data,
                                     FindExSearchNameMatch, NULL, 0);
        DWORD err = (dir->find == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
        fnd_free(wp);
        if (dir->find == INVALID_HANDLE_VALUE) {
            dir->iter_done = true;
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                return 0;
            errno = fnd_errno_from_win32(err);
            return -1;
        }
        dir->have_pending = true;
    }
    if (dir->iter_done)
        return 0;

    size_t used = 0;
    size_t count = 0;
    while (count < out_cap) {
        if (!dir->have_pending) {
            if (!FindNextFileW(dir->find, &dir->find_data)) {
                DWORD err = GetLastError();
                if (err == ERROR_NO_MORE_FILES) {
                    dir->iter_done = true;
                    break;
                }
                errno = fnd_errno_from_win32(err);
                return -1;
            }
        }
        dir->have_pending = false;
        const wchar_t *wname = dir->find_data.cFileName;
        if (wcscmp(wname, L".") == 0 || wcscmp(wname, L"..") == 0)
            continue;
        char *u = fnd_wide_to_utf8(wname, -1);
        if (!u) {
            dir->have_pending = true;
            errno = ENOMEM;
            return -1;
        }
        size_t ul = strlen(u);
        if (ul + 1 > name_cap - used) {
            fnd_free(u);
            if (count == 0) {
                dir->have_pending = true;
                errno = ENAMETOOLONG;
                return -1;
            }
            dir->have_pending = true;
            break;
        }
        memcpy(name_buf + used, u, ul + 1);
        fnd_free(u);
        out[count].name = name_buf + used;
        out[count].name_len = ul;
        out[count].d_off = 0;
        out[count].ino = 0;
        DWORD attr = dir->find_data.dwFileAttributes;
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT)
            out[count].d_type = FND_DT_LNK;
        else if (attr & FILE_ATTRIBUTE_DIRECTORY)
            out[count].d_type = FND_DT_DIR;
        else
            out[count].d_type = FND_DT_REG;
        used += ul + 1;
        count++;
    }
    *count_out = count;
    if (raw_used)
        *raw_used = 0;
    if (count == 0 && dir->iter_done)
        return 0;
    return 1;
}

int fnd_dir_is_empty(fnd_handle dir) {
    char name_buf[4096];
    struct fnd_dirent d;
    for (;;) {
        size_t count = 0, used = 0;
        int rc = fnd_dir_read_batch(dir, NULL, 0, name_buf, sizeof(name_buf),
                                    &d, 1, &count, &used);
        if (rc < 0)
            return -1;
        if (rc == 0)
            return 1;
        if (count > 0)
            return 0;
    }
}

static void ft_to_ts(const FILETIME *ft, struct fnd_timestamp *ts) {
    uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    int64_t sec = (int64_t)(t / 10000000ULL) - 11644473600LL;
    uint32_t nsec = (uint32_t)((t % 10000000ULL) * 100ULL);
    ts->tv_sec = sec;
    ts->tv_nsec = nsec;
}

static void stat_from_handle_info(const BY_HANDLE_FILE_INFORMATION *fi,
                                  bool as_symlink, struct fnd_stat *out) {
    memset(out, 0, sizeof(*out));
    out->stx_mask = FND_STAT_BASIC_STATS | FND_STAT_BTIME;
    DWORD attr = fi->dwFileAttributes;
    uint32_t mode;
    if (as_symlink)
        mode = FND_S_IFLNK | 0777u;
    else if (attr & FILE_ATTRIBUTE_DIRECTORY)
        mode = FND_S_IFDIR | 0777u;
    else
        mode = FND_S_IFREG | 0666u;
    if (!as_symlink && (attr & FILE_ATTRIBUTE_READONLY) &&
        !(attr & FILE_ATTRIBUTE_DIRECTORY))
        mode &= ~0222u;
    out->stx_mode = mode;
    out->stx_nlink = fi->nNumberOfLinks ? fi->nNumberOfLinks : 1;
    out->stx_uid = 0;
    out->stx_gid = 0;
    out->stx_ino = ((uint64_t)fi->nFileIndexHigh << 32) |
                   (uint64_t)fi->nFileIndexLow;
    out->stx_size = ((uint64_t)fi->nFileSizeHigh << 32) |
                    (uint64_t)fi->nFileSizeLow;
    out->stx_blocks = (out->stx_size + 511) / 512;
    out->stx_dev_major = fi->dwVolumeSerialNumber ? fi->dwVolumeSerialNumber : 1;
    out->stx_dev_minor = 0;
    ft_to_ts(&fi->ftCreationTime, &out->stx_btime);
    ft_to_ts(&fi->ftLastAccessTime, &out->stx_atime);
    ft_to_ts(&fi->ftLastWriteTime, &out->stx_mtime);
    out->stx_ctime = out->stx_mtime;
}

int fnd_stat_at(fnd_handle dir, const char *name, int flags,
                struct fnd_stat *out) {
    char *full;
    if (dir == FND_AT_FDCWD) {
        full = xstrdup(name);
    } else if (fnd_handle_valid(dir)) {
        full = path_join(dir->path, name);
    } else {
        errno = EBADF;
        return -1;
    }
    wchar_t *wpath = fnd_utf8_path_to_wide(full);
    fnd_free(full);
    if (!wpath) {
        errno = EINVAL;
        return -1;
    }
    DWORD cflags = FILE_FLAG_BACKUP_SEMANTICS;
    bool nofollow = (flags & FND_STAT_NOFOLLOW) != 0;
    if (nofollow)
        cflags |= FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE h = CreateFileW(wpath, FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, cflags, NULL);
    DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
    fnd_free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        errno = fnd_errno_from_win32(err);
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h, &fi)) {
        err = GetLastError();
        CloseHandle(h);
        errno = fnd_errno_from_win32(err);
        return -1;
    }
    CloseHandle(h);
    bool as_symlink = nofollow &&
                      (fi.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
    stat_from_handle_info(&fi, as_symlink, out);
    return 0;
}

int fnd_stat_path(const char *path, int flags, struct fnd_stat *out) {
    return fnd_stat_at(FND_AT_FDCWD, path, flags, out);
}

int fnd_fstat_handle(fnd_handle h, struct fnd_stat *out) {
    if (!h || h == FND_AT_FDCWD || h->h == INVALID_HANDLE_VALUE ||
        h->h == NULL) {
        errno = EBADF;
        return -1;
    }
    BY_HANDLE_FILE_INFORMATION fi;
    if (!GetFileInformationByHandle(h->h, &fi)) {
        errno = fnd_errno_from_win32(GetLastError());
        return -1;
    }
    stat_from_handle_info(&fi, false, out);
    return 0;
}

typedef struct {
    ULONG ReparseTag;
    USHORT ReparseDataLength;
    USHORT Reserved;
    union {
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            ULONG Flags;
            WCHAR PathBuffer[1];
        } SymbolicLinkReparseBuffer;
        struct {
            USHORT SubstituteNameOffset;
            USHORT SubstituteNameLength;
            USHORT PrintNameOffset;
            USHORT PrintNameLength;
            WCHAR PathBuffer[1];
        } MountPointReparseBuffer;
    };
} fnd_reparse_buffer;

static size_t copy_reparse_target(char *dst, size_t cap, const WCHAR *w,
                                  size_t wlen) {
    char *tmp = fnd_wide_to_utf8(w, (int)wlen);
    if (!tmp)
        return 0;
    for (char *p = tmp; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }
    const char *src = tmp;
    if (strncmp(tmp, "//?/UNC/", 8) == 0 ||
        strncmp(tmp, "/??/UNC/", 8) == 0) {
        /* Replace the prefix in-place by shifting; small enough. */
        size_t rest = strlen(tmp + 8);
        memmove(tmp + 2, tmp + 8, rest + 1);
        tmp[0] = '/';
        tmp[1] = '/';
        src = tmp;
    } else if (strncmp(tmp, "//?/", 4) == 0 ||
               strncmp(tmp, "/??/", 4) == 0) {
        src = tmp + 4;
    }
    size_t n = strlen(src);
    if (n > cap)
        n = cap;
    memcpy(dst, src, n);
    fnd_free(tmp);
    return n;
}

long fnd_readlink_at(fnd_handle dir, const char *name, char *buf, size_t cap) {
    char *full;
    if (dir == FND_AT_FDCWD) {
        full = xstrdup(name);
    } else if (fnd_handle_valid(dir)) {
        full = path_join(dir->path, name);
    } else {
        errno = EBADF;
        return -1;
    }
    wchar_t *wpath = fnd_utf8_path_to_wide(full);
    fnd_free(full);
    if (!wpath) {
        errno = EINVAL;
        return -1;
    }
    HANDLE h = CreateFileW(wpath, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS |
                               FILE_FLAG_OPEN_REPARSE_POINT,
                           NULL);
    DWORD err = (h == INVALID_HANDLE_VALUE) ? GetLastError() : 0;
    fnd_free(wpath);
    if (h == INVALID_HANDLE_VALUE) {
        errno = fnd_errno_from_win32(err);
        return -1;
    }
    size_t raw_cap = 16384;
    unsigned char *raw = fnd_malloc(raw_cap);
    if (!raw) {
        CloseHandle(h);
        errno = ENOMEM;
        return -1;
    }
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, raw,
                              (DWORD)raw_cap, &bytes, NULL);
    err = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (!ok) {
        fnd_free(raw);
        errno = fnd_errno_from_win32(err);
        return -1;
    }
    fnd_reparse_buffer *rb = (fnd_reparse_buffer *)raw;
    size_t out_len = 0;
    if (rb->ReparseTag == IO_REPARSE_TAG_SYMLINK) {
        USHORT off = rb->SymbolicLinkReparseBuffer.SubstituteNameOffset /
                     sizeof(WCHAR);
        USHORT len = rb->SymbolicLinkReparseBuffer.SubstituteNameLength /
                     sizeof(WCHAR);
        out_len = copy_reparse_target(
            buf, cap,
            rb->SymbolicLinkReparseBuffer.PathBuffer + off, len);
    } else if (rb->ReparseTag == IO_REPARSE_TAG_MOUNT_POINT) {
        USHORT off = rb->MountPointReparseBuffer.SubstituteNameOffset /
                     sizeof(WCHAR);
        USHORT len = rb->MountPointReparseBuffer.SubstituteNameLength /
                     sizeof(WCHAR);
        out_len = copy_reparse_target(
            buf, cap, rb->MountPointReparseBuffer.PathBuffer + off, len);
    } else {
        fnd_free(raw);
        errno = EINVAL;
        return -1;
    }
    fnd_free(raw);
    return (long)out_len;
}

int fnd_unlink_at(fnd_handle dir, const char *name) {
    char *full;
    if (dir == FND_AT_FDCWD) {
        full = xstrdup(name);
    } else if (fnd_handle_valid(dir)) {
        full = path_join(dir->path, name);
    } else {
        errno = EBADF;
        return -1;
    }
    wchar_t *wpath = fnd_utf8_path_to_wide(full);
    fnd_free(full);
    if (!wpath) {
        errno = EINVAL;
        return -1;
    }
    DWORD attr = GetFileAttributesW(wpath);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        fnd_free(wpath);
        errno = fnd_errno_from_win32(e);
        return -1;
    }
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        fnd_free(wpath);
#ifdef EISDIR
        errno = EISDIR;
#else
        errno = EACCES;
#endif
        return -1;
    }
    BOOL ok = DeleteFileW(wpath);
    if (!ok && (attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
        (attr & FILE_ATTRIBUTE_DIRECTORY))
        ok = RemoveDirectoryW(wpath);
    DWORD e = ok ? 0 : GetLastError();
    fnd_free(wpath);
    if (!ok) {
        errno = fnd_errno_from_win32(e);
        return -1;
    }
    return 0;
}

int fnd_rmdir(const char *path) {
    wchar_t *wpath = fnd_utf8_path_to_wide(path);
    if (!wpath) {
        errno = EINVAL;
        return -1;
    }
    BOOL ok = RemoveDirectoryW(wpath);
    DWORD e = ok ? 0 : GetLastError();
    fnd_free(wpath);
    if (!ok) {
        errno = fnd_errno_from_win32(e);
        return -1;
    }
    return 0;
}

void fnd_platform_init(void) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
}

char *fnd_getcwd(void) {
    DWORD need = GetCurrentDirectoryW(0, NULL);
    if (need == 0)
        return NULL;
    wchar_t *buf = fnd_malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (!buf)
        return NULL;
    DWORD got = GetCurrentDirectoryW(need + 1, buf);
    if (got == 0 || got > need) {
        fnd_free(buf);
        return NULL;
    }
    char *out = fnd_wide_path_to_utf8(buf, (int)got);
    fnd_free(buf);
    return out;
}
