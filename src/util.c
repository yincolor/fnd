#include "util.h"
#include "plat/fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <limits.h>
#include <stdarg.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#ifdef FND_USE_MIMALLOC
#include <mimalloc.h>
#endif

void *fnd_malloc(size_t n) {
#ifdef FND_USE_MIMALLOC
    return mi_malloc(n);
#else
    return malloc(n);
#endif
}

void *fnd_calloc(size_t n, size_t sz) {
#ifdef FND_USE_MIMALLOC
    return mi_calloc(n, sz);
#else
    return calloc(n, sz);
#endif
}

void *fnd_realloc(void *p, size_t n) {
#ifdef FND_USE_MIMALLOC
    return mi_realloc(p, n);
#else
    return realloc(p, n);
#endif
}

void fnd_free(void *p) {
#ifdef FND_USE_MIMALLOC
    mi_free(p);
#else
    free(p);
#endif
}

int fnd_vasprintf(char **out, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
#ifdef _WIN32
    int n = _vscprintf(fmt, ap2);
#else
    int n = vsnprintf(NULL, 0, fmt, ap2);
#endif
    va_end(ap2);
    if (n < 0) {
        *out = NULL;
        return -1;
    }
    char *buf = fnd_malloc((size_t)n + 1);
    if (!buf) {
        *out = NULL;
        return -1;
    }
    int n2 = vsnprintf(buf, (size_t)n + 1, fmt, ap);
    if (n2 < 0) {
        fnd_free(buf);
        *out = NULL;
        return -1;
    }
    *out = buf;
    return n2;
}

int fnd_asprintf(char **out, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int rc = fnd_vasprintf(out, fmt, ap);
    va_end(ap);
    return rc;
}

void *xmalloc(size_t n) {
    void *p = fnd_malloc(n ? n : 1);
    if (!p) {
        fputs("fnd: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xcalloc(size_t n, size_t sz) {
    void *p = fnd_calloc(n ? n : 1, sz ? sz : 1);
    if (!p) {
        fputs("fnd: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xrealloc(void *p, size_t n) {
    void *q = fnd_realloc(p, n ? n : 1);
    if (!q) {
        fputs("fnd: out of memory\n", stderr);
        abort();
    }
    return q;
}

char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* Length of the root prefix including its trailing separator where present:
   "/" -> 1, "C:/" -> 3, "//server/share/" -> length through the share. */
static size_t path_root_prefix_len(const char *p) {
    if (!p || !*p)
        return 0;
#ifndef _WIN32
    return p[0] == '/' ? 1 : 0;
#else
    if (p[0] == '/' || p[0] == '\\') {
        if (p[1] == '/' || p[1] == '\\') {
            size_t i = 2;
            while (p[i] && p[i] != '/' && p[i] != '\\')
                i++;
            if (p[i])
                i++;
            while (p[i] && p[i] != '/' && p[i] != '\\')
                i++;
            if (p[i])
                i++;
            return i;
        }
        return 1;
    }
    if (isalpha((unsigned char)p[0]) && p[1] == ':') {
        if (p[2] == '/' || p[2] == '\\')
            return 3;
        return 2;
    }
    return 0;
#endif
}

bool path_is_abs(const char *p) {
    if (!p || !*p)
        return false;
#ifdef _WIN32
    if (p[0] == '/' || p[0] == '\\')
        return true;
    return isalpha((unsigned char)p[0]) && p[1] == ':' &&
           (p[2] == '/' || p[2] == '\\');
#else
    return p[0] == '/';
#endif
}

bool path_is_root(const char *p) {
    if (!p || !*p)
        return false;
    size_t n = strlen(p);
    size_t root = path_root_prefix_len(p);
    while (n > root && (p[n - 1] == '/'
#ifdef _WIN32
                        || p[n - 1] == '\\'
#endif
                        ))
        n--;
    return n == root && root > 0;
}

char *path_join(const char *a, const char *b) {
    if (!a || !*a)
        return xstrdup(b);
    if (!b || !*b)
        return xstrdup(a);
    size_t al = strlen(a);
    size_t min_a = path_root_prefix_len(a);
    if (min_a == 0)
        min_a = 1;
    while (al > min_a && a[al - 1] == '/')
        al--;
    size_t bl = strlen(b);
    bool need_slash = !(al > 0 && a[al - 1] == '/');
    char *out = xmalloc(al + (need_slash ? 1 : 0) + bl + 1);
    memcpy(out, a, al);
    size_t pos = al;
    if (need_slash)
        out[pos++] = '/';
    memcpy(out + pos, b, bl);
    out[pos + bl] = '\0';
    return out;
}

char *path_trim_slashes(const char *path) {
    size_t n = strlen(path);
    size_t min_len = path_root_prefix_len(path);
    if (min_len < 1)
        min_len = 1;
    while (n > min_len && path[n - 1] == '/')
        n--;
    char *out = xstrndup(path, n);
#ifdef _WIN32
    for (char *p = out; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }
#endif
    return out;
}

const char *path_basename(const char *path) {
    if (!path)
        return "";
    size_t n = strlen(path);
    size_t root = path_root_prefix_len(path);
    while (n > root && path[n - 1] == '/')
        n--;
    if (n <= root)
        return path + n;
    const char *p = path + n;
    while (p > path && p[-1] != '/')
        p--;
    return p;
}

char *lexical_abs(const char *path) {
    char *full;
    if (!path || !*path) {
        char *cwd = fnd_getcwd();
        if (!cwd) {
#ifndef _WIN32
            return xstrdup("/");
#else
            return xstrdup(".");
#endif
        }
        return cwd;
    }
    if (path_is_abs(path)) {
        full = xstrdup(path);
    } else {
        char *cwd = fnd_getcwd();
        if (!cwd)
            return xstrdup(path);
        full = path_join(cwd, path);
        fnd_free(cwd);
    }
#ifdef _WIN32
    for (char *p = full; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }
#endif

    size_t prefix = path_root_prefix_len(full);
    if (prefix == 0) {
        /* Keep compatibility with the historical POSIX normalization. */
        size_t fl = strlen(full);
        char *tmp = xmalloc(fl + 2);
        tmp[0] = '/';
        memcpy(tmp + 1, full, fl + 1);
        fnd_free(full);
        full = tmp;
        prefix = 1;
    }

    size_t flen = strlen(full);
    char **parts = xmalloc((flen / 2 + 2) * sizeof(char *));
    size_t nparts = 0;
    char *copy = xstrdup(full + prefix);
    char *p = copy;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        char *start = p;
        while (*p && *p != '/')
            p++;
        if (*p)
            *p++ = '\0';
        if (strcmp(start, ".") == 0) {
            continue;
        } else if (strcmp(start, "..") == 0) {
            if (nparts > 0)
                nparts--;
        } else {
            parts[nparts++] = start;
        }
    }

    size_t total = prefix + 1;
    for (size_t i = 0; i < nparts; i++)
        total += strlen(parts[i]) + 1;
    char *out = xmalloc(total + 1);
    size_t pos = 0;
    memcpy(out, full, prefix);
    pos = prefix;
    if (pos == 0) {
        out[pos++] = '/';
    } else if (pos > 0 && out[pos - 1] != '/' && nparts > 0) {
        out[pos++] = '/';
    }
    for (size_t i = 0; i < nparts; i++) {
        size_t l = strlen(parts[i]);
        memcpy(out + pos, parts[i], l);
        pos += l;
        if (i + 1 < nparts)
            out[pos++] = '/';
    }
    if (pos == 0)
        out[pos++] = '/';
    out[pos] = '\0';
    fnd_free(parts);
    fnd_free(copy);
    fnd_free(full);
    return out;
}

uint64_t now_realtime_ns(void) {
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    const uint64_t epoch = 116444736000000000ULL;
    if (t <= epoch)
        return 0;
    return (t - epoch) * 100ULL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

uint64_t now_monotonic_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    if (freq.QuadPart <= 0)
        return 0;
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    uint64_t q = (uint64_t)(c.QuadPart / freq.QuadPart);
    uint64_t r = (uint64_t)(c.QuadPart % freq.QuadPart);
    return q * 1000000000ULL +
           (r * 1000000000ULL) / (uint64_t)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

bool parse_u64(const char *s, uint64_t *out) {
    if (!s || !*s)
        return false;
    uint64_t v = 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9')
            return false;
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10)
            return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

bool str_no_upper(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 'A' && *p <= 'Z')
            return false;
    }
    return true;
}

int fnd_strcasecmp(const char *a, const char *b) {
    for (;; a++, b++) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb)
            return ca - cb;
        if (ca == 0)
            return 0;
    }
}

int64_t parse_duration_seconds(const char *s, bool *ok) {
    *ok = false;
    if (!s || !*s)
        return 0;
    int64_t total = 0;
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!isdigit((unsigned char)*p))
            return 0;
        errno = 0;
        char *end = NULL;
        unsigned long long v = strtoull(p, &end, 10);
        if (errno || end == p)
            return 0;
        p = end;
        while (*p == ' ' || *p == '\t')
            p++;
        int64_t mult = 1;
        if (*p && !isdigit((unsigned char)*p)) {
            const char *u = p;
            while (*p && isalpha((unsigned char)*p))
                p++;
            size_t ul = (size_t)(p - u);
            char unit[16];
            if (ul >= sizeof(unit))
                return 0;
            for (size_t i = 0; i < ul; i++)
                unit[i] = (char)tolower((unsigned char)u[i]);
            unit[ul] = '\0';
            if (strcmp(unit, "s") == 0 || strcmp(unit, "sec") == 0 ||
                strcmp(unit, "second") == 0 || strcmp(unit, "seconds") == 0) {
                mult = 1;
            } else if (strcmp(unit, "m") == 0 || strcmp(unit, "min") == 0 ||
                       strcmp(unit, "minute") == 0 ||
                       strcmp(unit, "minutes") == 0) {
                mult = 60;
            } else if (strcmp(unit, "h") == 0 || strcmp(unit, "hr") == 0 ||
                       strcmp(unit, "hour") == 0 ||
                       strcmp(unit, "hours") == 0) {
                mult = 3600;
            } else if (strcmp(unit, "d") == 0 || strcmp(unit, "day") == 0 ||
                       strcmp(unit, "days") == 0) {
                mult = 86400;
            } else if (strcmp(unit, "w") == 0 || strcmp(unit, "week") == 0 ||
                       strcmp(unit, "weeks") == 0) {
                mult = 7 * 86400;
            } else if (strcmp(unit, "y") == 0 || strcmp(unit, "year") == 0 ||
                       strcmp(unit, "years") == 0) {
                mult = 365 * 86400;
            } else if (strcmp(unit, "mo") == 0 || strcmp(unit, "month") == 0 ||
                       strcmp(unit, "months") == 0) {
                mult = 30 * 86400;
            } else {
                return 0;
            }
        }
        if (v > (unsigned long long)(INT64_MAX / mult))
            return 0;
        int64_t add = (int64_t)v * mult;
        if (total > INT64_MAX - add)
            return 0;
        total += add;
    }
    *ok = true;
    return total;
}

static bool parse_fixed_uint(const char **p, int digits, int *out) {
    int v = 0;
    for (int i = 0; i < digits; i++) {
        if (**p < '0' || **p > '9')
            return false;
        v = v * 10 + (**p - '0');
        (*p)++;
    }
    *out = v;
    return true;
}

bool parse_date_time(const char *s, int64_t *sec, long *nsec) {
    if (!s || !*s)
        return false;
    if (nsec)
        *nsec = 0;
    if (s[0] == '@') {
        char *end = NULL;
        errno = 0;
        double d = strtod(s + 1, &end);
        if (errno || end == s + 1 || *end)
            return false;
        if (d < 0)
            return false;
        int64_t whole = (int64_t)d;
        if (sec)
            *sec = whole;
        if (nsec)
            *nsec = (long)((d - (double)whole) * 1e9 + 0.5);
        return true;
    }
    const char *p = s;
    int year, mon, day, hour = 0, minute = 0, second = 0;
    if (!parse_fixed_uint(&p, 4, &year) || *p++ != '-')
        return false;
    if (!parse_fixed_uint(&p, 2, &mon) || *p++ != '-')
        return false;
    if (!parse_fixed_uint(&p, 2, &day))
        return false;
    if (*p == ' ' || *p == 'T') {
        p++;
        if (!parse_fixed_uint(&p, 2, &hour) || *p++ != ':')
            return false;
        if (!parse_fixed_uint(&p, 2, &minute))
            return false;
        if (*p == ':') {
            p++;
            if (!parse_fixed_uint(&p, 2, &second))
                return false;
        }
    }
    if (*p != '\0')
        return false;
    if (year < 1900 || mon < 1 || mon > 12 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
        second < 0 || second > 60)
        return false;
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = year - 1900;
    tm.tm_mon = mon - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = second;
    tm.tm_isdst = -1;
    time_t t = mktime(&tm);
    if (t == (time_t)-1)
        return false;
    if (sec)
        *sec = (int64_t)t;
    return true;
}

struct tm *fnd_localtime_r(time_t t, struct tm *out) {
#ifdef _WIN32
    if (localtime_s(out, &t) != 0)
        return NULL;
    return out;
#else
    return localtime_r(&t, out);
#endif
}

bool fnd_get_hostname(char *buf, size_t cap) {
    if (!buf || cap == 0)
        return false;
#ifdef _WIN32
    DWORD n = (DWORD)(cap > 0xffffffffu ? 0xffffffffu : cap);
    if (!GetComputerNameA(buf, &n)) {
        buf[0] = '\0';
        return false;
    }
    buf[n < cap ? n : cap - 1] = '\0';
    return true;
#else
    if (gethostname(buf, cap) != 0) {
        buf[0] = '\0';
        return false;
    }
    buf[cap - 1] = '\0';
    return true;
#endif
}

void fnd_file_lock(FILE *f) {
#ifdef _WIN32
    _lock_file(f);
#else
    flockfile(f);
#endif
}

void fnd_file_unlock(FILE *f) {
#ifdef _WIN32
    _unlock_file(f);
#else
    funlockfile(f);
#endif
}
