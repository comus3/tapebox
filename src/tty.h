/* tty: the terminal's state around the UI: raw mode, alternate screen, mouse, and the way back on every
 * exit path. */
#ifndef TB_TTY_H
#define TB_TTY_H

#include <signal.h>
#include <stdbool.h>

/* Raw mode, alternate screen, hidden cursor, mouse + focus reporting. Installs SIGINT/SIGTERM/SIGHUP
 * (set tb_tty_quit), SIGWINCH (sets tb_tty_winch) and SIGSEGV/SIGABRT/SIGBUS/SIGFPE/SIGILL handlers that
 * restore the terminal and re-raise. False when stdin/stdout are not a terminal. */
bool tb_tty_open(int *w, int *h);
void tb_tty_close(void);                 /* idempotent: the reset string, the saved termios */
const char *tb_tty_reset_string(void);   /* what close writes: leaves the alternate screen etc. */
bool tb_tty_size(int *w, int *h);
extern volatile sig_atomic_t tb_tty_quit, tb_tty_winch;

#endif
