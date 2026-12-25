#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "plat/process.h"
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

int fnd_process_start(char *const argv[], const char *chdir_path,
                      struct fnd_process *out) {
    if (!argv || !argv[0])
        return EINVAL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (chdir_path && *chdir_path)
        posix_spawn_file_actions_addchdir_np(&fa, chdir_path);
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return rc;
    out->pid = (int)pid;
    return 0;
}

int fnd_process_wait(struct fnd_process *p,
                     bool (*stop_requested)(void *), void *ctx) {
    pid_t pid = (pid_t)p->pid;
    int status = 0;
    for (;;) {
        pid_t wr = waitpid(pid, &status, 0);
        if (wr == pid)
            break;
        if (wr < 0 && errno == EINTR) {
            if (stop_requested && stop_requested(ctx))
                kill(pid, SIGTERM);
            continue;
        }
        return 127;
    }
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return 1;
}
