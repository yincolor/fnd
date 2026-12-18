#ifndef FND_GLOB_H
#define FND_GLOB_H

#include <stdbool.h>
#include <stddef.h>

enum glob_kind {
    GLOB_GENERAL = 0,
    GLOB_EXACT,
    GLOB_PREFIX,
    GLOB_SUFFIX,
    GLOB_CONTAINS
};

struct glob_pat {
    char *poly;      /* human readable pattern, for debugging */
    char *lit;       /* literal used by fast paths */
    size_t lit_len;
    enum glob_kind kind;
    bool ci;
    bool path_mode;
    bool valid;
};

void glob_init(struct glob_pat *g, const char *pattern, bool ci, bool path_mode);
void glob_free(struct glob_pat *g);

/* str may not be NUL terminated for the _n variants. */
bool glob_match_n(const struct glob_pat *g, const char *str, size_t len);
bool glob_match(const struct glob_pat *g, const char *str);

/* Direct general matching, used by tests and simple call sites. */
bool glob_match_raw(const char *pattern, const char *str, bool ci, bool path_mode);

#endif
