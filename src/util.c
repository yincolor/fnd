#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <limits.h>
#include <sched.h>

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("fnd: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) {
        fputs("fnd: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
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

char *path_join(const char *a, const char *b) {
    if (!a || !*a)
        return xstrdup(b);
    if (!b || !*b)
        return xstrdup(a);
    size_t al = strlen(a);
    while (al > 1 && a[al - 1] == '/')
        al--;
    size_t bl = strlen(b);
    bool need_slash = !(al == 1 && a[0] == '/');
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
    while (n > 1 && path[n - 1] == '/')
        n--;
    return xstrndup(path, n);
}

const char *path_basename(const char *path) {
    if (!path)
        return "";
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/')
        n--;
    const char *end = path + n;
    const char *p = end;
    while (p > path && p[-1] != '/')
        p--;
    return p;
}

char *lexical_abs(const char *path) {
    char *full;
    if (!path || !*path) {
        char *cwd = getcwd(NULL, 0);
        if (!cwd)
            return xstrdup("/");
        return cwd;
    }
    if (path[0] == '/') {
        full = xstrdup(path);
    } else {
        char *cwd = getcwd(NULL, 0);
        if (!cwd) {
            free(cwd);
            return xstrdup(path);
        }
        full = path_join(cwd, path);
        free(cwd);
    }

    size_t flen = strlen(full);
    char **parts = xmalloc((flen / 2 + 2) * sizeof(char *));
    size_t nparts = 0;
    char *save = NULL;
    char *copy = xstrdup(full);
    /* Split on '/' manually to avoid strtok confusion. */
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
    free(save);

    size_t total = 1;
    for (size_t i = 0; i < nparts; i++)
        total += strlen(parts[i]) + 1;
    char *out = xmalloc(total + 1);
    size_t pos = 0;
    out[pos++] = '/';
    for (size_t i = 0; i < nparts; i++) {
        size_t l = strlen(parts[i]);
        memcpy(out + pos, parts[i], l);
        pos += l;
        if (i + 1 < nparts)
            out[pos++] = '/';
    }
    out[pos] = '\0';
    free(parts);
    free(copy);
    free(full);
    return out;
}

int available_cpus(void) {
#ifdef CPU_COUNT
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) {
        int n = CPU_COUNT(&set);
        if (n > 0)
            return n;
    }
#endif
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

int physical_cores(void) {
    /* Read topology core_id / physical_package_id for each online cpu. */
    DIR *d = opendir("/sys/devices/system/cpu");
    if (d) {
        struct { int pkg; int core; } seen[1024];
        size_t nseen = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "cpu", 3) != 0 || !isdigit((unsigned char)de->d_name[3]))
                continue;
            char path[512];
            snprintf(path, sizeof(path),
                     "/sys/devices/system/cpu/%s/topology/core_id", de->d_name);
            FILE *f = fopen(path, "r");
            if (!f)
                continue;
            int core = -1;
            if (fscanf(f, "%d", &core) != 1) {
                fclose(f);
                continue;
            }
            fclose(f);
            snprintf(path, sizeof(path),
                     "/sys/devices/system/cpu/%s/topology/physical_package_id", de->d_name);
            int pkg = 0;
            f = fopen(path, "r");
            if (f) {
                if (fscanf(f, "%d", &pkg) != 1)
                    pkg = 0;
                fclose(f);
            }
            bool dup = false;
            for (size_t i = 0; i < nseen; i++) {
                if (seen[i].pkg == pkg && seen[i].core == core) {
                    dup = true;
                    break;
                }
            }
            if (!dup && nseen < sizeof(seen) / sizeof(seen[0]))
                seen[nseen++] = (typeof(seen[0])){ pkg, core };
        }
        closedir(d);
        if (nseen > 0)
            return (int)nseen;
    }
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

uint64_t now_realtime_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

uint64_t now_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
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
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_isdst = -1;
    const char *formats[] = {
        "%Y-%m-%d %H:%M:%S",
        "%Y-%m-%dT%H:%M:%S",
        "%Y-%m-%d %H:%M",
        "%Y-%m-%dT%H:%M",
        "%Y-%m-%d",
        NULL
    };
    for (int i = 0; formats[i]; i++) {
        memset(&tm, 0, sizeof(tm));
        tm.tm_isdst = -1;
        char *end = strptime(s, formats[i], &tm);
        if (end && *end == '\0') {
            time_t t = mktime(&tm);
            if (t == (time_t)-1)
                return false;
            if (sec)
                *sec = (int64_t)t;
            return true;
        }
    }
    return false;
}
