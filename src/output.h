#ifndef FND_OUTPUT_H
#define FND_OUTPUT_H

#include "fnd.h"
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

#define FND_COLOR_SLOTS 13

struct output_state {
    int fd;
    pthread_mutex_t lock;
    bool color;
    bool print0;
    _Atomic bool pipe_error;
    _Atomic bool *stop_flag;
    char *styles[FND_COLOR_SLOTS];
};

struct out_buf {
    char *data;
    size_t len;
    size_t cap;
};

void output_init(struct output_state *st, const struct options *opt);
void output_destroy(struct output_state *st);

void out_buf_init(struct out_buf *b);
void out_buf_free(struct out_buf *b);
void out_buf_flush(struct out_buf *b, struct output_state *st);
void out_emit(struct out_buf *b, struct output_state *st,
              const char *path, size_t len, unsigned kind, uint32_t mode);
void out_emit_ex(struct out_buf *b, struct output_state *st,
                 const char *path, size_t len, unsigned kind, uint32_t mode,
                 bool trailing_slash);
void out_emit_raw(struct out_buf *b, struct output_state *st,
                  const char *data, size_t len);

#endif
