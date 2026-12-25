#include "plat/signal.h"
#include "plat/thread.h"

static fnd_signal_cb g_cb;

static BOOL WINAPI fnd_console_ctrl(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
        if (g_cb)
            g_cb(2);
        return TRUE;
    case CTRL_BREAK_EVENT:
        if (g_cb)
            g_cb(3);
        return TRUE;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        if (g_cb)
            g_cb(1);
        return TRUE;
    default:
        return FALSE;
    }
}

int fnd_signal_install(fnd_signal_cb cb) {
    g_cb = cb;
    return SetConsoleCtrlHandler(fnd_console_ctrl, TRUE) ? 0 : -1;
}

void fnd_signal_uninstall(void) {
    SetConsoleCtrlHandler(fnd_console_ctrl, FALSE);
    g_cb = NULL;
}

void fnd_set_sigpipe(bool find_mode) {
    (void)find_mode;
}
