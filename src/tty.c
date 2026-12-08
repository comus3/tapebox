/* tty: see tty.h. The fatal-signal handler uses only write, tcsetattr, sigaction and raise
 * (async-signal-safe); everything it reads was prepared before the handler was installed. */
#include "tty.h"

#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

volatile sig_atomic_t tb_tty_quit, tb_tty_winch;

/* Handler state: the handler cannot be given arguments, so these are the one place that needs globals. */
static struct termios saved;
static volatile sig_atomic_t opened;

/* mouse reporting, focus, bracketed paste off, then the alternate screen and the cursor */
static const char ENTER[] = "\x1b[?1049h\x1b[?25l\x1b[?2004l\x1b[?1000h\x1b[?1002h\x1b[?1006h\x1b[?1004h";
static const char RESET[] =
    "\x1b[?2026l\x1b[?1004l\x1b[?1006l\x1b[?1002l\x1b[?1000l\x1b[0m\x1b[?25h\x1b[?1049l";

const char *tb_tty_reset_string(void)
{
    return RESET;
}

static void write_all(const char *s, size_t n)
{
    while (n > 0) {
        ssize_t r = write(STDOUT_FILENO, s, n);
        if (r <= 0) return; /* EIO after the terminal went away: nothing more to do */
        s += r;
        n -= (size_t)r;
    }
}

static void restore(void)
{
    write_all(RESET, sizeof RESET - 1);
    tcsetattr(STDIN_FILENO, TCSANOW, &saved);
}

static void on_quit(int sig)
{
    (void)sig;
    tb_tty_quit = 1;
}

static void on_winch(int sig)
{
    (void)sig;
    tb_tty_winch = 1;
}

static void on_fatal(int sig)
{
    if (opened) {
        opened = 0;
        restore();
    }
    signal(sig, SIG_DFL); /* default action: core dump or abort, with the terminal already usable */
    raise(sig);
}

static void handle(int sig, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL); /* no SA_RESTART: a blocked poll wakes up and sees the flag */
}

bool tb_tty_size(int *w, int *h)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0) return false;
    *w = ws.ws_col;
    *h = ws.ws_row;
    return true;
}

bool tb_tty_open(int *w, int *h)
{
    if (opened) return false;
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return false;
    struct termios raw;
    if (tcgetattr(STDIN_FILENO, &saved) != 0) return false;
    raw = saved;
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tb_tty_quit = 0;
    tb_tty_winch = 0;
    /* handlers first: from the first byte we write, every way out restores the terminal */
    handle(SIGINT, on_quit);
    handle(SIGTERM, on_quit);
    handle(SIGHUP, on_quit);
    handle(SIGWINCH, on_winch);
    handle(SIGSEGV, on_fatal);
    handle(SIGABRT, on_fatal);
    handle(SIGBUS, on_fatal);
    handle(SIGFPE, on_fatal);
    handle(SIGILL, on_fatal);
    opened = 1;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        opened = 0;
        return false;
    }
    write_all(ENTER, sizeof ENTER - 1);
    if (!tb_tty_size(w, h)) {
        *w = 80;
        *h = 24;
    }
    return true;
}

void tb_tty_close(void)
{
    if (!opened) return;
    opened = 0;
    restore();
}
