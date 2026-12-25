#include "plat/signal.h"
#include <signal.h>
#include <string.h>

static fnd_signal_cb g_cb;
static struct sigaction g_old_int;
static struct sigaction g_old_term;
static bool g_installed;

static void fnd_signal_handler(int signo) {
    if (g_cb)
        g_cb(signo);
}

int fnd_signal_install(fnd_signal_cb cb) {
    g_cb = cb;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fnd_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, &g_old_int) != 0)
        return -1;
    if (sigaction(SIGTERM, &sa, &g_old_term) != 0) {
        sigaction(SIGINT, &g_old_int, NULL);
        return -1;
    }
    g_installed = true;
    return 0;
}

void fnd_signal_uninstall(void) {
    if (!g_installed)
        return;
    sigaction(SIGINT, &g_old_int, NULL);
    sigaction(SIGTERM, &g_old_term, NULL);
    g_installed = false;
    g_cb = NULL;
}

void fnd_set_sigpipe(bool find_mode) {
    signal(SIGPIPE, find_mode ? SIG_DFL : SIG_IGN);
}
