#include "queue.h"
#include "util.h"
#include <string.h>
#include <stdlib.h>

void ws_init(struct ws_deque *q, size_t cap) {
    size_t n = 1;
    while (n < cap)
        n <<= 1;
    q->cap = n;
    q->mask = n - 1;
    atomic_init(&q->top, 0);
    atomic_init(&q->bottom, 0);
    q->buf = NULL;
}

void ws_destroy(struct ws_deque *q) {
    fnd_free(q->buf);
    q->buf = NULL;
}

static void ws_alloc_buf(struct ws_deque *q) {
    q->buf = (_Atomic(struct work_item *) *)xmalloc(
        q->cap * sizeof(*q->buf));
    for (size_t i = 0; i < q->cap; i++)
        atomic_init(&q->buf[i], NULL);
}

bool ws_push(struct ws_deque *q, struct work_item *it) {
    size_t b = atomic_load_explicit(&q->bottom, memory_order_relaxed);
    size_t t = atomic_load_explicit(&q->top, memory_order_acquire);
    if (b - t >= q->cap)
        return false;
    if (!q->buf)
        ws_alloc_buf(q);
    atomic_store_explicit(&q->buf[b & q->mask], it, memory_order_relaxed);
    atomic_store_explicit(&q->bottom, b + 1, memory_order_release);
    return true;
}

bool ws_pop(struct ws_deque *q, struct work_item **out) {
    size_t b = atomic_load_explicit(&q->bottom, memory_order_relaxed);
    size_t t = atomic_load_explicit(&q->top, memory_order_acquire);
    if (b <= t)
        return false;
    b--;
    atomic_store_explicit(&q->bottom, b, memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    t = atomic_load_explicit(&q->top, memory_order_relaxed);
    if (t <= b) {
        *out = atomic_load_explicit(&q->buf[b & q->mask], memory_order_relaxed);
        if (t == b) {
            size_t expected = t;
            if (!atomic_compare_exchange_strong_explicit(
                    &q->top, &expected, t + 1,
                    memory_order_seq_cst, memory_order_relaxed)) {
                atomic_store_explicit(&q->bottom, b + 1, memory_order_relaxed);
                return false;
            }
            atomic_store_explicit(&q->bottom, b + 1, memory_order_relaxed);
        }
        return true;
    }
    atomic_store_explicit(&q->bottom, b + 1, memory_order_relaxed);
    return false;
}

size_t ws_steal_batch(struct ws_deque *victim, struct work_item **out, size_t max) {
    /* Steal one item at a time. A batch read-before-CAS can duplicate slots
       because the owner may concurrently pop intermediate bottom slots without
       touching top; a single top-slot claim plus CAS only conflicts with the
       owner's last-element CAS and is race-free. Work items are directory/shard
       tasks (not per-file), so the extra CAS per stolen task is negligible. */
    size_t got = 0;
    while (got < max) {
        size_t t = atomic_load_explicit(&victim->top, memory_order_acquire);
        atomic_thread_fence(memory_order_seq_cst);
        size_t b = atomic_load_explicit(&victim->bottom, memory_order_acquire);
        if (t >= b)
            break;
        struct work_item *it = atomic_load_explicit(&victim->buf[t & victim->mask],
                                                    memory_order_relaxed);
        size_t expected = t;
        if (!atomic_compare_exchange_strong_explicit(
                &victim->top, &expected, t + 1,
                memory_order_seq_cst, memory_order_relaxed))
            break;
        out[got++] = it;
    }
    return got;
}
