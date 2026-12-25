#ifndef FND_PLAT_SIGNAL_H
#define FND_PLAT_SIGNAL_H

#include <stdbool.h>

typedef void (*fnd_signal_cb)(int signo);

/* Install SIGINT/SIGTERM (POSIX) or console control handlers (Windows). */
int fnd_signal_install(fnd_signal_cb cb);
void fnd_signal_uninstall(void);

/* Configure SIGPIPE handling (no-op on Windows). */
void fnd_set_sigpipe(bool find_mode);

#endif
