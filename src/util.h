#ifndef FND_UTIL_H
#define FND_UTIL_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <string.h>
#include <stdarg.h>

#ifdef _WIN32
#ifndef strtok_r
#define strtok_r strtok_s
#endif
#endif

/* Allocation wrappers (mimalloc on Windows, libc elsewhere). */
void *fnd_malloc(size_t n);
void *fnd_calloc(size_t n, size_t sz);
void *fnd_realloc(void *p, size_t n);
void fnd_free(void *p);
int fnd_vasprintf(char **out, const char *fmt, va_list ap);
int fnd_asprintf(char **out, const char *fmt, ...);

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

/* Join two path fragments, collapsing the separator when needed. */
char *path_join(const char *a, const char *b);

/* Lexically normalize a path into an absolute path (no symlink resolution). */
char *lexical_abs(const char *path);

/* Strip trailing slashes, except for a filesystem root. */
char *path_trim_slashes(const char *path);

const char *path_basename(const char *path);
bool path_is_abs(const char *path);
bool path_is_root(const char *path);

int physical_cores(void);
int available_cpus(void);

uint64_t now_realtime_ns(void);
uint64_t now_monotonic_ns(void);

bool parse_u64(const char *s, uint64_t *out);

/* Returns true if pattern contains no ASCII uppercase letters. */
bool str_no_upper(const char *s);
int fnd_strcasecmp(const char *a, const char *b);

/* Parse durations like 10s, 5m, 2h, 1d, 2w, 1y, words (min/day/week/...),
   optionally chained. */
int64_t parse_duration_seconds(const char *s, bool *ok);

/* Parse an absolute time point: @epoch, YYYY-MM-DD, YYYY-MM-DD HH:MM[:SS],
   YYYY-MM-DDTHH:MM[:SS]. */
bool parse_date_time(const char *s, int64_t *sec, long *nsec);

/* Thread-safe wrappers for common POSIX helpers. */
struct tm *fnd_localtime_r(time_t t, struct tm *out);
bool fnd_get_hostname(char *buf, size_t cap);
void fnd_file_lock(FILE *f);
void fnd_file_unlock(FILE *f);

#endif
