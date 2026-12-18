#ifndef FND_REGEX_H
#define FND_REGEX_H

#include <stdbool.h>
#include <stddef.h>

struct regex_pat {
    void *code;   /* pcre2_code* */
    char *pref_lit; /* optional mandatory literal prefilter */
    size_t pref_len;
    bool pref_ci;
    bool jit;
    bool valid;
};

struct regex_thread {
    void *match_data;
    void *match_context;
    void *jit_stack;
};

bool regex_init(struct regex_pat *r, const char *pattern, bool ci, char **errmsg);
void regex_free(struct regex_pat *r);

void regex_thread_init(struct regex_thread *t);
void regex_thread_free(struct regex_thread *t);

bool regex_match(const struct regex_pat *r, struct regex_thread *t,
                 const char *subject, size_t len);

#endif
