#include "regex.h"
#include "util.h"
#include "fastscan.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

/* Extract a conservative mandatory literal prefix.  If the pattern can match
   without this prefix (e.g. top-level alternation or a quantified prefix
   character), return NULL and let PCRE2 do all the work. */
static char *regex_extract_literal(const char *pattern, bool ci, size_t *len_out,
                                   bool *ci_out) {
    if (!pattern || !*pattern)
        return NULL;
    int depth = 0;
    bool in_class = false;
    for (const char *p = pattern; *p; p++) {
        if (*p == '\\') {
            if (!p[1])
                break;
            p++;
            continue;
        }
        if (in_class) {
            if (*p == ']')
                in_class = false;
            continue;
        }
        if (*p == '[') {
            in_class = true;
            continue;
        }
        if (*p == '(') {
            depth++;
            continue;
        }
        if (*p == ')' && depth > 0) {
            depth--;
            continue;
        }
        if (*p == '|' && depth == 0)
            return NULL;
    }
    const char *p = pattern;
    if (*p == '^')
        p++;
    char *lit = xmalloc(strlen(p) + 1);
    size_t len = 0;
    while (*p) {
        unsigned char c;
        if (*p == '\\') {
            if (!p[1])
                break;
            unsigned char n = (unsigned char)p[1];
            if ((n >= '0' && n <= '9') ||
                (n >= 'A' && n <= 'Z') || (n >= 'a' && n <= 'z'))
                break;
            c = n;
            p += 2;
        } else if (*p == '*' || *p == '?' || *p == '+' || *p == '{' ||
                   *p == '}' || *p == '(' || *p == ')' || *p == '[' ||
                   *p == ']' || *p == '|' || *p == '.' || *p == '^' ||
                   *p == '$') {
            break;
        } else {
            c = (unsigned char)*p++;
        }
        if (*p == '*' || *p == '+' || *p == '?' || *p == '{')
            break;
        if (ci && c >= 0x80) {
            len = 0;
            break;
        }
        lit[len++] = (char)c;
    }
    if (len == 0) {
        fnd_free(lit);
        return NULL;
    }
    lit[len] = '\0';
    *len_out = len;
    *ci_out = ci;
    return lit;
}

bool regex_init(struct regex_pat *r, const char *pattern, bool ci, char **errmsg) {
    memset(r, 0, sizeof(*r));
    int errcode = 0;
    PCRE2_SIZE erroffset = 0;
    uint32_t options = 0;
    if (ci)
        options |= PCRE2_CASELESS;
    pcre2_code *code = pcre2_compile((PCRE2_SPTR)pattern, PCRE2_ZERO_TERMINATED,
                                     options, &errcode, &erroffset, NULL);
    if (!code) {
        PCRE2_UCHAR buf[256];
        pcre2_get_error_message(errcode, buf, sizeof(buf));
        size_t n = strlen(pattern) + strlen((char *)buf) + 128;
        *errmsg = xmalloc(n);
        snprintf(*errmsg, n, "invalid regex at offset %zu: %s",
                 (size_t)erroffset, (char *)buf);
        return false;
    }
    int jitret = pcre2_jit_compile(code, PCRE2_JIT_COMPLETE);
    r->jit = (jitret == 0);
    r->code = code;
    r->pref_lit = regex_extract_literal(pattern, ci, &r->pref_len,
                                        &r->pref_ci);
    r->valid = true;
    return true;
}

void regex_free(struct regex_pat *r) {
    if (r->code)
        pcre2_code_free((pcre2_code *)r->code);
    fnd_free(r->pref_lit);
    memset(r, 0, sizeof(*r));
}

void regex_thread_init(struct regex_thread *t) {
    memset(t, 0, sizeof(*t));
}

/* Lazily allocate PCRE2 match data/JIT stack on the first regex use, so
   pure glob/name queries do not pay for PCRE2 allocations per worker. */
static void regex_thread_ensure(struct regex_thread *t) {
    if (!t || t->match_data)
        return;
    t->match_data = pcre2_match_data_create(32, NULL);
    t->match_context = pcre2_match_context_create(NULL);
    t->jit_stack = pcre2_jit_stack_create(64 * 1024, 1024 * 1024, NULL);
    if (t->match_context && t->jit_stack)
        pcre2_jit_stack_assign((pcre2_match_context *)t->match_context, NULL,
                               (pcre2_jit_stack *)t->jit_stack);
}

void regex_thread_free(struct regex_thread *t) {
    if (t->jit_stack)
        pcre2_jit_stack_free((pcre2_jit_stack *)t->jit_stack);
    if (t->match_context)
        pcre2_match_context_free((pcre2_match_context *)t->match_context);
    if (t->match_data)
        pcre2_match_data_free((pcre2_match_data *)t->match_data);
    memset(t, 0, sizeof(*t));
}

bool regex_match(const struct regex_pat *r, struct regex_thread *t,
                 const char *subject, size_t len) {
    if (!r->valid || !t)
        return false;
    if (r->pref_lit) {
        bool found = r->pref_ci
                         ? fnd_contains_ci(subject, len, r->pref_lit,
                                           r->pref_len)
                         : fnd_contains(subject, len, r->pref_lit,
                                        r->pref_len);
        if (!found)
            return false;
    }
    regex_thread_ensure(t);
    if (!t->match_data)
        return false;
    int rc = pcre2_match((pcre2_code *)r->code, (PCRE2_SPTR)subject, len,
                         0, 0, (pcre2_match_data *)t->match_data,
                         (pcre2_match_context *)t->match_context);
    return rc >= 0;
}
