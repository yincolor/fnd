#ifndef FND_UTIL_H
#define FND_UTIL_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

/* Join two path fragments, collapsing the separator when needed. */
char *path_join(const char *a, const char *b);

/* Lexically normalize a path into an absolute path (no symlink resolution). */
char *lexical_abs(const char *path);

/* Strip trailing slashes, except for "/". Returns newly allocated string. */
char *path_trim_slashes(const char *path);

const char *path_basename(const char *path);

int physical_cores(void);
int available_cpus(void);

uint64_t now_realtime_ns(void);
uint64_t now_monotonic_ns(void);

bool parse_u64(const char *s, uint64_t *out);

/* Returns true if pattern contains no ASCII uppercase letters. */
bool str_no_upper(const char *s);

/* Parse durations like 10s, 5m, 2h, 1d, 2w, 1y, words (min/day/week/...),
   optionally chained. */
int64_t parse_duration_seconds(const char *s, bool *ok);

/* Parse an absolute time point: @epoch, YYYY-MM-DD, YYYY-MM-DD HH:MM[:SS],
   YYYY-MM-DDTHH:MM[:SS]. */
bool parse_date_time(const char *s, int64_t *sec, long *nsec);

#endif
