#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "plat/fs.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

static int map_open_flags(int flags) {
    int oflags = (flags & FND_OPEN_WRONLY) ? O_WRONLY : O_RDONLY;
    if (flags & FND_OPEN_CREAT)
        oflags |= O_CREAT;
    if (flags & FND_OPEN_APPEND)
        oflags |= O_APPEND;
    oflags |= O_CLOEXEC;
    return oflags;
}

fnd_handle fnd_file_open(const char *path, int flags, int mode) {
    int fd = open(path, map_open_flags(flags), mode);
    if (fd < 0)
        return FND_INVALID_HANDLE;
    return (fnd_handle)fd;
}

fnd_handle fnd_file_open_at(fnd_handle dir, const char *name, int flags,
                            int mode) {
    int oflags = map_open_flags(flags);
    if (dir == FND_AT_FDCWD)
        return fnd_file_open(name, flags, mode);
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return FND_INVALID_HANDLE;
    }
    int fd = openat((int)dir, name, oflags, mode);
    if (fd < 0)
        return FND_INVALID_HANDLE;
    return (fnd_handle)fd;
}

fnd_handle fnd_dir_open(const char *path, bool follow) {
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    if (!follow)
        flags |= O_NOFOLLOW;
    int fd = open(path, flags);
    if (fd < 0)
        return FND_INVALID_HANDLE;
    return (fnd_handle)fd;
}

fnd_handle fnd_dir_open_at(fnd_handle dir, const char *name, bool follow) {
    if (dir == FND_AT_FDCWD)
        return fnd_dir_open(name, follow);
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return FND_INVALID_HANDLE;
    }
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    if (!follow)
        flags |= O_NOFOLLOW;
    int fd = openat((int)dir, name, flags);
    if (fd < 0)
        return FND_INVALID_HANDLE;
    return (fnd_handle)fd;
}

fnd_handle fnd_dir_dup(fnd_handle dir) {
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return FND_INVALID_HANDLE;
    }
    int fd = dup((int)dir);
    if (fd < 0)
        return FND_INVALID_HANDLE;
    return (fnd_handle)fd;
}

void fnd_handle_close(fnd_handle h) {
    if (fnd_handle_valid(h))
        close((int)h);
}

fnd_handle fnd_stdin_handle(void) {
    return (fnd_handle)STDIN_FILENO;
}

long fnd_file_read(fnd_handle h, void *buf, size_t n) {
    if (!fnd_handle_valid(h)) {
        errno = EBADF;
        return -1;
    }
    for (;;) {
        ssize_t r = read((int)h, buf, n);
        if (r < 0 && errno == EINTR)
            continue;
        return (long)r;
    }
}

long fnd_file_write(fnd_handle h, const void *buf, size_t n) {
    if (!fnd_handle_valid(h)) {
        errno = EBADF;
        return -1;
    }
    for (;;) {
        ssize_t w = write((int)h, buf, n);
        if (w < 0 && errno == EINTR)
            continue;
        return (long)w;
    }
}

long fnd_stdout_write(const void *buf, size_t n) {
    for (;;) {
        ssize_t w = write(STDOUT_FILENO, buf, n);
        if (w < 0 && errno == EINTR)
            continue;
        return (long)w;
    }
}

bool fnd_stdout_is_tty(void) {
    return isatty(STDOUT_FILENO) == 1;
}

int fnd_dir_read_batch(fnd_handle dir,
                       char *raw_buf, size_t raw_cap,
                       char *name_buf, size_t name_cap,
                       struct fnd_dirent *out, size_t out_cap,
                       size_t *count_out, size_t *raw_used) {
    (void)name_buf;
    (void)name_cap;
    *count_out = 0;
    if (raw_used)
        *raw_used = 0;
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return -1;
    }
    for (;;) {
        long n = syscall(SYS_getdents64, (int)dir, raw_buf, raw_cap);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (raw_used)
            *raw_used = (size_t)n;
        if (n == 0)
            return 0;

        size_t cnt = 0;
        size_t pos = 0;
        while (pos + offsetof(struct linux_dirent64, d_name) + 1 <= (size_t)n) {
            struct linux_dirent64 *de = (void *)(raw_buf + pos);
            if (de->d_reclen < offsetof(struct linux_dirent64, d_name) + 1 ||
                pos + de->d_reclen > (size_t)n)
                break;
            const char *nm = de->d_name;
            size_t nmlen = strnlen(nm, de->d_reclen -
                                       offsetof(struct linux_dirent64, d_name));
            if ((nmlen == 1 && nm[0] == '.') ||
                (nmlen == 2 && nm[0] == '.' && nm[1] == '.')) {
                pos += de->d_reclen;
                continue;
            }
            if (cnt < out_cap) {
                out[cnt].name = nm;
                out[cnt].name_len = nmlen;
                out[cnt].d_off = de->d_off;
                out[cnt].ino = de->d_ino;
                out[cnt].d_type = de->d_type;
                cnt++;
            }
            pos += de->d_reclen;
        }
        if (cnt > 0) {
            *count_out = cnt;
            return 1;
        }
        /* The buffer only contained "." and ".."; fetch the next chunk. */
    }
}

int fnd_dir_is_empty(fnd_handle dir) {
    char raw[4096];
    struct fnd_dirent d;
    for (;;) {
        size_t count = 0, used = 0;
        int rc = fnd_dir_read_batch(dir, raw, sizeof(raw), NULL, 0, &d, 1,
                                    &count, &used);
        if (rc < 0)
            return -1;
        if (rc == 0)
            return 1;
        if (count > 0)
            return 0;
    }
}

static void map_timestamp(struct fnd_timestamp *dst, int64_t sec, int64_t nsec) {
    dst->tv_sec = sec;
    dst->tv_nsec = (uint32_t)(nsec < 0 ? 0 : nsec);
}

int fnd_stat_at(fnd_handle dir, const char *name, int flags,
                struct fnd_stat *out) {
    int dfd;
    if (dir == FND_AT_FDCWD)
        dfd = AT_FDCWD;
    else if (fnd_handle_valid(dir))
        dfd = (int)dir;
    else {
        errno = EBADF;
        return -1;
    }
    int atflags = 0;
    if (flags & FND_STAT_NOFOLLOW)
        atflags |= AT_SYMLINK_NOFOLLOW;
#ifdef AT_NO_AUTOMOUNT
    if (flags & FND_STAT_NO_AUTOMOUNT)
        atflags |= AT_NO_AUTOMOUNT;
#endif
    struct statx stx;
    if (statx(dfd, name, atflags, STATX_BASIC_STATS | STATX_BTIME, &stx) != 0)
        return -1;
    memset(out, 0, sizeof(*out));
    out->stx_mask = (uint32_t)stx.stx_mask;
    out->stx_mode = stx.stx_mode;
    out->stx_nlink = stx.stx_nlink;
    out->stx_uid = stx.stx_uid;
    out->stx_gid = stx.stx_gid;
    out->stx_ino = stx.stx_ino;
    out->stx_size = stx.stx_size;
    out->stx_blocks = stx.stx_blocks;
    out->stx_dev_major = stx.stx_dev_major;
    out->stx_dev_minor = stx.stx_dev_minor;
    out->stx_rdev_major = stx.stx_rdev_major;
    out->stx_rdev_minor = stx.stx_rdev_minor;
    map_timestamp(&out->stx_atime, stx.stx_atime.tv_sec, stx.stx_atime.tv_nsec);
    map_timestamp(&out->stx_btime, stx.stx_btime.tv_sec, stx.stx_btime.tv_nsec);
    map_timestamp(&out->stx_ctime, stx.stx_ctime.tv_sec, stx.stx_ctime.tv_nsec);
    map_timestamp(&out->stx_mtime, stx.stx_mtime.tv_sec, stx.stx_mtime.tv_nsec);
    return 0;
}

int fnd_stat_path(const char *path, int flags, struct fnd_stat *out) {
    return fnd_stat_at(FND_AT_FDCWD, path, flags, out);
}

int fnd_fstat_handle(fnd_handle h, struct fnd_stat *out) {
    if (!fnd_handle_valid(h)) {
        errno = EBADF;
        return -1;
    }
    struct stat st;
    if (fstat((int)h, &st) != 0)
        return -1;
    memset(out, 0, sizeof(*out));
    out->stx_mask = FND_STAT_BASIC_STATS;
    out->stx_mode = (uint32_t)st.st_mode;
    out->stx_nlink = (uint32_t)st.st_nlink;
    out->stx_uid = (uint32_t)st.st_uid;
    out->stx_gid = (uint32_t)st.st_gid;
    out->stx_ino = (uint64_t)st.st_ino;
    out->stx_size = (uint64_t)st.st_size;
    out->stx_blocks = (uint64_t)st.st_blocks;
    out->stx_dev_major = (uint32_t)major(st.st_dev);
    out->stx_dev_minor = (uint32_t)minor(st.st_dev);
    out->stx_rdev_major = (uint32_t)major(st.st_rdev);
    out->stx_rdev_minor = (uint32_t)minor(st.st_rdev);
    map_timestamp(&out->stx_atime, (int64_t)st.st_atim.tv_sec,
                  (int64_t)st.st_atim.tv_nsec);
    map_timestamp(&out->stx_mtime, (int64_t)st.st_mtim.tv_sec,
                  (int64_t)st.st_mtim.tv_nsec);
    map_timestamp(&out->stx_ctime, (int64_t)st.st_ctim.tv_sec,
                  (int64_t)st.st_ctim.tv_nsec);
    return 0;
}

long fnd_readlink_at(fnd_handle dir, const char *name, char *buf, size_t cap) {
    for (;;) {
        ssize_t n;
        if (dir == FND_AT_FDCWD)
            n = readlink(name, buf, cap);
        else if (fnd_handle_valid(dir))
            n = readlinkat((int)dir, name, buf, cap);
        else {
            errno = EBADF;
            return -1;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return (long)n;
    }
}

int fnd_unlink_at(fnd_handle dir, const char *name) {
    if (dir == FND_AT_FDCWD)
        return unlink(name);
    if (!fnd_handle_valid(dir)) {
        errno = EBADF;
        return -1;
    }
    return unlinkat((int)dir, name, 0);
}

int fnd_rmdir(const char *path) {
    return rmdir(path);
}

void fnd_platform_init(void) {
}

char *fnd_getcwd(void) {
    return getcwd(NULL, 0);
}
