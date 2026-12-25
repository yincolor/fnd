#ifndef FND_PLAT_PROCESS_H
#define FND_PLAT_PROCESS_H

#include <stdbool.h>

struct fnd_process {
#ifdef _WIN32
    void *handle;
#else
    int pid;
#endif
};

/* Start argv (NULL-terminated) optionally in chdir_path.
   Returns 0 on success or an errno-style error code on failure. */
int fnd_process_start(char *const argv[], const char *chdir_path,
                      struct fnd_process *out);

/* Wait for completion. The callback is polled to detect interruption; on
   interruption the child is terminated. Returns 0..255 for normal exit,
   128+signal when killed by a signal, or 127 on wait failure. */
int fnd_process_wait(struct fnd_process *p,
                     bool (*stop_requested)(void *), void *ctx);

#endif
