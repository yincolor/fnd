#include "output.h"
#include "util.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>

#define OUT_BUF_CAP (256 * 1024)

enum color_slot {
    CS_FI = 0, CS_DI, CS_LN, CS_PI, CS_SO, CS_BD, CS_CD,
    CS_EX, CS_SU, CS_SG, CS_OW, CS_TW, CS_ST
};

static const char *default_style(enum color_slot slot) {
    switch (slot) {
    case CS_FI: return "";
    case CS_DI: return "01;34";
    case CS_LN: return "01;36";
    case CS_PI: return "40;33";
    case CS_SO: return "01;35";
    case CS_BD: return "40;33;01";
    case CS_CD: return "40;33;01";
    case CS_EX: return "01;32";
    case CS_SU: return "37;41";
    case CS_SG: return "30;43";
    case CS_OW: return "34;42";
    case CS_TW: return "30;42";
    case CS_ST: return "37;44";
    }
    return "";
}

/* Normalize an LS_COLORS SGR value the way fd/lscolors emits it:
   bold/attribute flags, then background, then foreground, then others. */
static char *normalize_sgr(const char *val) {
    if (!val || !*val)
        return xstrdup("");
    char *copy = xstrdup(val);
    char *flags[16], *bg[8], *fg[8], *rest[16];
    size_t nf = 0, nb = 0, nfg = 0, nr = 0;
    char *save = NULL;
    for (char *tok = strtok_r(copy, ";", &save); tok;
         tok = strtok_r(NULL, ";", &save)) {
        char *end = NULL;
        long v = strtol(tok, &end, 10);
        if (end == tok || *end) {
            if (nr < 16) rest[nr++] = tok;
            continue;
        }
        char num[32];
        snprintf(num, sizeof(num), "%ld", v);
        memcpy(tok, num, strlen(num) + 1);
        if (v == 0) {
            continue;
        } else if (v == 1 || v == 2 || v == 3 || v == 4 || v == 5 ||
                   v == 7 || v == 8 || v == 9) {
            if (nf < 16) flags[nf++] = tok;
        } else if ((v >= 40 && v <= 47) || (v >= 100 && v <= 107)) {
            if (nb < 8) bg[nb++] = tok;
        } else if ((v >= 30 && v <= 37) || (v >= 90 && v <= 97)) {
            if (nfg < 8) fg[nfg++] = tok;
        } else if (nr < 16) {
            rest[nr++] = tok;
        }
    }
    size_t total = 1;
    for (size_t i = 0; i < nf; i++) total += strlen(flags[i]) + 1;
    for (size_t i = 0; i < nb; i++) total += strlen(bg[i]) + 1;
    for (size_t i = 0; i < nfg; i++) total += strlen(fg[i]) + 1;
    for (size_t i = 0; i < nr; i++) total += strlen(rest[i]) + 1;
    char *out = xmalloc(total + 1);
    size_t pos = 0;
    #define APPEND_TOK(arr, n) do { \
        for (size_t _i = 0; _i < (n); _i++) { \
            if (pos) out[pos++] = ';'; \
            size_t _l = strlen((arr)[_i]); \
            memcpy(out + pos, (arr)[_i], _l); \
            pos += _l; \
        } \
    } while (0)
    APPEND_TOK(flags, nf);
    APPEND_TOK(bg, nb);
    APPEND_TOK(fg, nfg);
    APPEND_TOK(rest, nr);
    #undef APPEND_TOK
    out[pos] = '\0';
    free(copy);
    return out;
}

static int slot_for_key(const char *k) {
    if (strcmp(k, "fi") == 0) return CS_FI;
    if (strcmp(k, "di") == 0) return CS_DI;
    if (strcmp(k, "ln") == 0) return CS_LN;
    if (strcmp(k, "pi") == 0) return CS_PI;
    if (strcmp(k, "so") == 0) return CS_SO;
    if (strcmp(k, "bd") == 0) return CS_BD;
    if (strcmp(k, "cd") == 0) return CS_CD;
    if (strcmp(k, "ex") == 0) return CS_EX;
    if (strcmp(k, "su") == 0) return CS_SU;
    if (strcmp(k, "sg") == 0) return CS_SG;
    if (strcmp(k, "ow") == 0) return CS_OW;
    if (strcmp(k, "tw") == 0) return CS_TW;
    if (strcmp(k, "st") == 0) return CS_ST;
    return -1;
}

static void init_styles(struct output_state *st) {
    for (int i = 0; i < FND_COLOR_SLOTS; i++)
        st->styles[i] = normalize_sgr(default_style((enum color_slot)i));
    const char *env = getenv("LS_COLORS");
    if (!env || !*env)
        return;
    char *copy = xstrdup(env);
    char *save = NULL;
    for (char *tok = strtok_r(copy, ":", &save); tok;
         tok = strtok_r(NULL, ":", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq)
            continue;
        *eq = '\0';
        int slot = slot_for_key(tok);
        if (slot < 0)
            continue;
        free(st->styles[slot]);
        st->styles[slot] = normalize_sgr(eq + 1);
    }
    free(copy);
}

void output_init(struct output_state *st, const struct options *opt) {
    memset(st, 0, sizeof(*st));
    st->fd = STDOUT_FILENO;
    pthread_mutex_init(&st->lock, NULL);
    atomic_init(&st->pipe_error, false);
    st->stop_flag = NULL;
    st->print0 = opt->print0;
    if (opt->color_mode == 1)
        st->color = true;
    else if (opt->color_mode == 2)
        st->color = false;
    else
        st->color = isatty(STDOUT_FILENO) && !opt->print0;
    if (st->color)
        init_styles(st);
}

void output_destroy(struct output_state *st) {
    for (int i = 0; i < FND_COLOR_SLOTS; i++)
        free(st->styles[i]);
    pthread_mutex_destroy(&st->lock);
}

void out_buf_init(struct out_buf *b) {
    b->cap = 0;
    b->len = 0;
    b->data = NULL;
}

void out_buf_free(struct out_buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static void write_all(int fd, const char *p, size_t n,
                      struct output_state *st) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            if (errno == EPIPE) {
                atomic_store_explicit(&st->pipe_error, true,
                                      memory_order_relaxed);
                if (st->stop_flag)
                    atomic_store_explicit(st->stop_flag, true,
                                          memory_order_relaxed);
            }
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

void out_buf_flush(struct out_buf *b, struct output_state *st) {
    if (b->len == 0)
        return;
    pthread_mutex_lock(&st->lock);
    write_all(st->fd, b->data, b->len, st);
    pthread_mutex_unlock(&st->lock);
    b->len = 0;
}

static void append_bytes(struct out_buf *b, struct output_state *st,
                         const char *p, size_t n) {
    if (!b->data) {
        b->cap = OUT_BUF_CAP;
        b->data = xmalloc(b->cap);
    }
    while (n > 0) {
        size_t avail = b->cap - b->len;
        if (avail == 0) {
            out_buf_flush(b, st);
            avail = b->cap;
        }
        size_t take = n < avail ? n : avail;
        memcpy(b->data + b->len, p, take);
        b->len += take;
        p += take;
        n -= take;
    }
}

void out_emit_raw(struct out_buf *b, struct output_state *st,
                  const char *data, size_t len) {
    append_bytes(b, st, data, len);
}

void out_emit(struct out_buf *b, struct output_state *st,
              const char *path, size_t len, unsigned kind, uint32_t mode) {
    out_emit_ex(b, st, path, len, kind, mode, false);
}

static const char *style_code(const struct output_state *st, unsigned kind,
                              uint32_t mode) {
    int slot = CS_FI;
    if (kind == KIND_DIR) {
        bool ow = (mode & 0002) != 0;
        bool sticky = (mode & 01000) != 0;
        if (sticky && ow)
            slot = CS_TW;
        else if (ow)
            slot = CS_OW;
        else if (sticky)
            slot = CS_ST;
        else
            slot = CS_DI;
    } else if (kind == KIND_FILE) {
        if (mode & 04000)
            slot = CS_SU;
        else if (mode & 02000)
            slot = CS_SG;
        else if (mode & 0111)
            slot = CS_EX;
        else
            slot = CS_FI;
    } else if (kind == KIND_SYMLINK) {
        slot = CS_LN;
    } else if (kind == KIND_SOCKET) {
        slot = CS_SO;
    } else if (kind == KIND_PIPE) {
        slot = CS_PI;
    } else if (kind == KIND_BLOCK) {
        slot = CS_BD;
    } else if (kind == KIND_CHAR) {
        slot = CS_CD;
    } else {
        slot = CS_FI;
    }
    const char *code = st->styles[slot];
    return (code && *code) ? code : NULL;
}

static void append_sgr(struct out_buf *b, struct output_state *st,
                       const char *code) {
    append_bytes(b, st, "\x1b[", 2);
    append_bytes(b, st, code, strlen(code));
    append_bytes(b, st, "m", 1);
}

static void append_styled(struct out_buf *b, struct output_state *st,
                          const char *code, const char *p, size_t n) {
    if (!code) {
        append_bytes(b, st, p, n);
        return;
    }
    append_sgr(b, st, code);
    append_bytes(b, st, p, n);
    append_bytes(b, st, "\x1b[0m", 4);
}

void out_emit_ex(struct out_buf *b, struct output_state *st,
                 const char *path, size_t len, unsigned kind, uint32_t mode,
                 bool trailing_slash) {
    if (st->color) {
        const char *slash = NULL;
        for (size_t i = len; i > 0; i--) {
            if (path[i - 1] == '/') {
                slash = path + i - 1;
                break;
            }
        }
        size_t prefix_len = slash ? (size_t)(slash - path + 1) : 0;
        const char *di = st->styles[CS_DI];
        if (prefix_len > 0)
            append_styled(b, st, (di && *di) ? di : NULL, path, prefix_len);
        const char *base = path + prefix_len;
        size_t base_len = len - prefix_len;
        const char *code = style_code(st, kind, mode);
        append_styled(b, st, code, base, base_len);
        if (trailing_slash)
            append_styled(b, st, (di && *di) ? di : NULL, "/", 1);
    } else {
        append_bytes(b, st, path, len);
        if (trailing_slash)
            append_bytes(b, st, "/", 1);
    }
    char term = st->print0 ? '\0' : '\n';
    append_bytes(b, st, &term, 1);
}
