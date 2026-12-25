#include "plat/thread.h"
#include "util.h"
#include <errno.h>
#include <sched.h>
#include <unistd.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

int fnd_mutex_init(fnd_mutex_t *m) {
    return pthread_mutex_init(&m->m, NULL);
}

void fnd_mutex_destroy(fnd_mutex_t *m) {
    pthread_mutex_destroy(&m->m);
}

void fnd_mutex_lock(fnd_mutex_t *m) {
    pthread_mutex_lock(&m->m);
}

void fnd_mutex_unlock(fnd_mutex_t *m) {
    pthread_mutex_unlock(&m->m);
}

int fnd_cond_init(fnd_cond_t *c) {
    return pthread_cond_init(&c->c, NULL);
}

void fnd_cond_destroy(fnd_cond_t *c) {
    pthread_cond_destroy(&c->c);
}

void fnd_cond_wait(fnd_cond_t *c, fnd_mutex_t *m) {
    int rc;
    do {
        rc = pthread_cond_wait(&c->c, &m->m);
    } while (rc == EINTR);
}

void fnd_cond_signal(fnd_cond_t *c) {
    pthread_cond_signal(&c->c);
}

void fnd_cond_broadcast(fnd_cond_t *c) {
    pthread_cond_broadcast(&c->c);
}

int fnd_thread_create(fnd_thread_t *t, void *(*fn)(void *), void *arg) {
    if (pthread_create(&t->id, NULL, fn, arg) != 0) {
        t->valid = false;
        return -1;
    }
    t->valid = true;
    return 0;
}

void fnd_thread_join(fnd_thread_t t, void **ret) {
    if (!t.valid)
        return;
    pthread_join(t.id, ret);
}

bool fnd_thread_valid(fnd_thread_t t) {
    return t.valid;
}

void fnd_once(fnd_once_t *o, void (*fn)(void)) {
    pthread_once(&o->o, fn);
}

void fnd_yield(void) {
    sched_yield();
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
        struct core_id {
            int pkg;
            int core;
        };
        struct core_id seen[1024];
        size_t nseen = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "cpu", 3) != 0 ||
                !isdigit((unsigned char)de->d_name[3]))
                continue;
            char path[512];
            snprintf(path, sizeof(path),
                     "/sys/devices/system/cpu/%s/topology/core_id",
                     de->d_name);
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
                     "/sys/devices/system/cpu/%s/topology/physical_package_id",
                     de->d_name);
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
            if (!dup && nseen < sizeof(seen) / sizeof(seen[0])) {
                seen[nseen].pkg = pkg;
                seen[nseen].core = core;
                nseen++;
            }
        }
        closedir(d);
        if (nseen > 0)
            return (int)nseen;
    }
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}
