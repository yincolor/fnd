#ifndef FND_PLAT_FS_H
#define FND_PLAT_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

#ifdef _WIN32
#ifndef ELOOP
#define ELOOP 114
#endif
#ifndef ENOTEMPTY
#define ENOTEMPTY 41
#endif
#ifndef ENOTSUP
#define ENOTSUP 129
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP ENOTSUP
#endif
#endif

#ifdef _WIN32
typedef struct fnd_handle_s *fnd_handle;
#define FND_INVALID_HANDLE ((fnd_handle)0)
/* A sentinel distinct from INVALID_HANDLE_VALUE and normal handles. */
#define FND_AT_FDCWD ((fnd_handle)(uintptr_t)1)
#else
typedef intptr_t fnd_handle;
#define FND_INVALID_HANDLE ((fnd_handle)-1)
#define FND_AT_FDCWD ((fnd_handle)-2)
#endif

static inline bool fnd_handle_valid(fnd_handle h) {
    return h != FND_INVALID_HANDLE && h != FND_AT_FDCWD;
}

/* Portable file type bits (matching the Linux/POSIX encoding). */
#define FND_S_IFMT   0170000u
#define FND_S_IFSOCK 0140000u
#define FND_S_IFLNK  0120000u
#define FND_S_IFREG  0100000u
#define FND_S_IFBLK  0060000u
#define FND_S_IFDIR  0040000u
#define FND_S_IFCHR  0020000u
#define FND_S_IFIFO  0010000u
#define FND_S_ISMT(m, t) (((m) & FND_S_IFMT) == (t))
#define FND_S_ISDIR(m) FND_S_ISMT((m), FND_S_IFDIR)
#define FND_S_ISREG(m) FND_S_ISMT((m), FND_S_IFREG)
#define FND_S_ISLNK(m) FND_S_ISMT((m), FND_S_IFLNK)
#define FND_S_ISFIFO(m) FND_S_ISMT((m), FND_S_IFIFO)
#define FND_S_ISSOCK(m) FND_S_ISMT((m), FND_S_IFSOCK)
#define FND_S_ISBLK(m) FND_S_ISMT((m), FND_S_IFBLK)
#define FND_S_ISCHR(m) FND_S_ISMT((m), FND_S_IFCHR)

/* Portable d_type values (same numeric encoding as Linux DT_*). */
#define FND_DT_UNKNOWN 0
#define FND_DT_FIFO    1
#define FND_DT_CHR     2
#define FND_DT_DIR     4
#define FND_DT_BLK     6
#define FND_DT_REG     8
#define FND_DT_LNK     10
#define FND_DT_SOCK    12
#define FND_DT_WHT     14

/* stat(2)-like flags. */
#define FND_STAT_NOFOLLOW    0x100u
#define FND_STAT_NO_AUTOMOUNT 0x200u
#define FND_STAT_BASIC_STATS 0x00000fffu
#define FND_STAT_BTIME       0x00000800u

struct fnd_timestamp {
    int64_t tv_sec;
    uint32_t tv_nsec;
};

struct fnd_stat {
    uint32_t stx_mask;
    uint32_t stx_mode;
    uint32_t stx_nlink;
    uint32_t stx_uid;
    uint32_t stx_gid;
    uint64_t stx_ino;
    uint64_t stx_size;
    uint64_t stx_blocks;
    uint32_t stx_dev_major;
    uint32_t stx_dev_minor;
    uint32_t stx_rdev_major;
    uint32_t stx_rdev_minor;
    struct fnd_timestamp stx_atime;
    struct fnd_timestamp stx_btime;
    struct fnd_timestamp stx_ctime;
    struct fnd_timestamp stx_mtime;
};

static inline uint64_t fnd_stat_dev(const struct fnd_stat *st) {
    return ((uint64_t)st->stx_dev_major << 32) | (uint64_t)st->stx_dev_minor;
}

struct fnd_dirent {
    const char *name;
    size_t name_len;
    int64_t d_off;
    uint64_t ino;
    unsigned char d_type;
};

/* Generic file/directory handles. */
#define FND_OPEN_RDONLY 0u
#define FND_OPEN_WRONLY 1u
#define FND_OPEN_CREAT  2u
#define FND_OPEN_APPEND 4u

fnd_handle fnd_file_open(const char *path, int flags, int mode);
fnd_handle fnd_file_open_at(fnd_handle dir, const char *name, int flags,
                            int mode);
fnd_handle fnd_dir_open(const char *path, bool follow);
fnd_handle fnd_dir_open_at(fnd_handle dir, const char *name, bool follow);
fnd_handle fnd_dir_dup(fnd_handle dir);
void fnd_handle_close(fnd_handle h);
fnd_handle fnd_stdin_handle(void);

long fnd_file_read(fnd_handle h, void *buf, size_t n);
long fnd_file_write(fnd_handle h, const void *buf, size_t n);
long fnd_stdout_write(const void *buf, size_t n);
bool fnd_stdout_is_tty(void);

/* Returns 1 if a batch of entries was produced, 0 at end of directory,
   -1 on error (errno set). Entries' names point into raw_buf (POSIX) or
   name_buf (Windows) and stay valid until the next call. */
int fnd_dir_read_batch(fnd_handle dir,
                       char *raw_buf, size_t raw_cap,
                       char *name_buf, size_t name_cap,
                       struct fnd_dirent *out, size_t out_cap,
                       size_t *count_out, size_t *raw_used);
/* Returns 1 if empty, 0 if non-empty, -1 on error. */
int fnd_dir_is_empty(fnd_handle dir);

int fnd_stat_at(fnd_handle dir, const char *name, int flags,
                struct fnd_stat *out);
int fnd_stat_path(const char *path, int flags, struct fnd_stat *out);
int fnd_fstat_handle(fnd_handle h, struct fnd_stat *out);
long fnd_readlink_at(fnd_handle dir, const char *name, char *buf, size_t cap);
int fnd_unlink_at(fnd_handle dir, const char *name);
int fnd_rmdir(const char *path);

/* Platform initialization and current working directory (UTF-8, '/' paths). */
void fnd_platform_init(void);
char *fnd_getcwd(void);

#endif
