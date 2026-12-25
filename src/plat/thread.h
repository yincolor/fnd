#ifndef FND_PLAT_THREAD_H
#define FND_PLAT_THREAD_H

#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

typedef struct fnd_mutex { SRWLOCK lock; } fnd_mutex_t;
typedef struct fnd_cond { CONDITION_VARIABLE cv; } fnd_cond_t;
typedef struct fnd_once { INIT_ONCE once; } fnd_once_t;
typedef struct fnd_thread { HANDLE handle; } fnd_thread_t;
#define FND_ONCE_INIT { INIT_ONCE_STATIC_INIT }
#else
#include <pthread.h>

typedef struct fnd_mutex { pthread_mutex_t m; } fnd_mutex_t;
typedef struct fnd_cond { pthread_cond_t c; } fnd_cond_t;
typedef struct fnd_once { pthread_once_t o; } fnd_once_t;
typedef struct fnd_thread { pthread_t id; bool valid; } fnd_thread_t;
#define FND_ONCE_INIT { PTHREAD_ONCE_INIT }
#endif

int fnd_mutex_init(fnd_mutex_t *m);
void fnd_mutex_destroy(fnd_mutex_t *m);
void fnd_mutex_lock(fnd_mutex_t *m);
void fnd_mutex_unlock(fnd_mutex_t *m);

int fnd_cond_init(fnd_cond_t *c);
void fnd_cond_destroy(fnd_cond_t *c);
void fnd_cond_wait(fnd_cond_t *c, fnd_mutex_t *m);
void fnd_cond_signal(fnd_cond_t *c);
void fnd_cond_broadcast(fnd_cond_t *c);

int fnd_thread_create(fnd_thread_t *t, void *(*fn)(void *), void *arg);
void fnd_thread_join(fnd_thread_t t, void **ret);
bool fnd_thread_valid(fnd_thread_t t);

void fnd_once(fnd_once_t *o, void (*fn)(void));

void fnd_yield(void);
int available_cpus(void);
int physical_cores(void);

#endif
