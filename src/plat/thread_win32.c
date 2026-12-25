#include "plat/thread.h"
#include "util.h"
#include <process.h>
#include <stdlib.h>
#include <stdint.h>

int fnd_mutex_init(fnd_mutex_t *m) {
    InitializeSRWLock(&m->lock);
    return 0;
}

void fnd_mutex_destroy(fnd_mutex_t *m) {
    (void)m;
}

void fnd_mutex_lock(fnd_mutex_t *m) {
    AcquireSRWLockExclusive(&m->lock);
}

void fnd_mutex_unlock(fnd_mutex_t *m) {
    ReleaseSRWLockExclusive(&m->lock);
}

int fnd_cond_init(fnd_cond_t *c) {
    InitializeConditionVariable(&c->cv);
    return 0;
}

void fnd_cond_destroy(fnd_cond_t *c) {
    (void)c;
}

void fnd_cond_wait(fnd_cond_t *c, fnd_mutex_t *m) {
    SleepConditionVariableSRW(&c->cv, &m->lock, INFINITE, 0);
}

void fnd_cond_signal(fnd_cond_t *c) {
    WakeConditionVariable(&c->cv);
}

void fnd_cond_broadcast(fnd_cond_t *c) {
    WakeAllConditionVariable(&c->cv);
}

struct fnd_win_thread_ctx {
    void *(*fn)(void *);
    void *arg;
};

static unsigned __stdcall fnd_thread_entry(void *p) {
    struct fnd_win_thread_ctx *ctx = p;
    void *(*fn)(void *) = ctx->fn;
    void *arg = ctx->arg;
    fnd_free(ctx);
    (void)fn(arg);
    return 0;
}

int fnd_thread_create(fnd_thread_t *t, void *(*fn)(void *), void *arg) {
    struct fnd_win_thread_ctx *ctx = fnd_malloc(sizeof(*ctx));
    if (!ctx)
        return -1;
    ctx->fn = fn;
    ctx->arg = arg;
    uintptr_t h = _beginthreadex(NULL, 0, fnd_thread_entry, ctx, 0, NULL);
    if (h == 0) {
        fnd_free(ctx);
        t->handle = NULL;
        return -1;
    }
    t->handle = (HANDLE)h;
    return 0;
}

void fnd_thread_join(fnd_thread_t t, void **ret) {
    if (ret)
        *ret = NULL;
    if (!t.handle)
        return;
    WaitForSingleObject(t.handle, INFINITE);
    CloseHandle(t.handle);
}

bool fnd_thread_valid(fnd_thread_t t) {
    return t.handle != NULL;
}

struct fnd_once_ctx {
    void (*fn)(void);
};

static BOOL CALLBACK fnd_once_trampoline(PINIT_ONCE once, PVOID param,
                                         PVOID *ctx) {
    (void)once;
    (void)ctx;
    struct fnd_once_ctx *c = param;
    c->fn();
    return TRUE;
}

void fnd_once(fnd_once_t *o, void (*fn)(void)) {
    struct fnd_once_ctx ctx;
    ctx.fn = fn;
    InitOnceExecuteOnce(&o->once, fnd_once_trampoline, &ctx, NULL);
}

void fnd_yield(void) {
    SwitchToThread();
}

static int popcount_mask(DWORD_PTR m) {
    int c = 0;
    while (m) {
        m &= (m - 1);
        c++;
    }
    return c;
}

int available_cpus(void) {
    DWORD_PTR proc_mask = 0, sys_mask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask) &&
        proc_mask) {
        int n = popcount_mask(proc_mask);
        if (n > 0)
            return n;
    }
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
}

int physical_cores(void) {
    DWORD len = 0;
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, NULL,
                                          &len) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return available_cpus();
    }
    if (len == 0)
        return available_cpus();
    unsigned char *buf = fnd_malloc(len);
    if (!buf)
        return available_cpus();
    if (!GetLogicalProcessorInformationEx(
            RelationProcessorCore,
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len)) {
        fnd_free(buf);
        return available_cpus();
    }
    int count = 0;
    size_t off = 0;
    while (off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= len) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *info =
            (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + off);
        if ((size_t)info->Size < sizeof(*info) || off + info->Size > len)
            break;
        if (info->Relationship == RelationProcessorCore)
            count++;
        off += info->Size;
    }
    fnd_free(buf);
    return count > 0 ? count : available_cpus();
}
