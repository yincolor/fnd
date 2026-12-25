#ifndef FND_QUEUE_H
#define FND_QUEUE_H

#include "fnd.h"
#include <stdatomic.h>

struct id_node;

struct work_item {
    char *fs_path;
    char *disp_path;
    uint32_t depth;
    bool is_root;
    bool ignore_loaded;
    int root_idx;
    int64_t start_off;
    struct ignore_set *ignore;
    bool in_git_repo;
    struct id_node *chain;
    fnd_handle dirfd;
    uint64_t root_dev;
    bool root_dev_set;
    uint32_t shard_count;
    bool shard_fixed;
    /* Optional pre-parsed batch of entries (large directoriy pipeline). */
    void *batch_dents;
    char *batch_names;
    size_t batch_count;
};

struct ws_deque {
    _Atomic size_t top;
    _Atomic size_t bottom;
    _Atomic(struct work_item *) *buf;
    size_t cap;
    size_t mask;
};

void ws_init(struct ws_deque *q, size_t cap);
void ws_destroy(struct ws_deque *q);
bool ws_push(struct ws_deque *q, struct work_item *it);
bool ws_pop(struct ws_deque *q, struct work_item **out);
size_t ws_steal_batch(struct ws_deque *victim, struct work_item **out, size_t max);

#endif
