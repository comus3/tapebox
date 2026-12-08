/* tty on a pseudo-terminal of our own: the entry and the way back, never the real terminal. */
#define _XOPEN_SOURCE 600
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "tty.h"

static size_t slurp(int fd, char *out, size_t cap)
{
    size_t n = 0;
    ssize_t r;
    while (n + 1 < cap && (r = read(fd, out + n, cap - n - 1)) > 0) n += (size_t)r;
    out[n] = '\0';
    return n;
}

int main(void)
{
    int master, slave;
    struct winsize ws = {24, 80, 0, 0};
    CHECK(openpty(&master, &slave, NULL, NULL, &ws) == 0);
    fcntl(master, F_SETFL, O_NONBLOCK);

    int in0 = dup(STDIN_FILENO), out0 = dup(STDOUT_FILENO);
    dup2(slave, STDIN_FILENO);
    dup2(slave, STDOUT_FILENO);

    struct termios before, raw, after;
    tcgetattr(STDIN_FILENO, &before);
    int w = 0, h = 0;
    bool ok = tb_tty_open(&w, &h);
    tcgetattr(STDIN_FILENO, &raw);
    char got[512];
    slurp(master, got, sizeof got);
    CHECK(ok && w == 80 && h == 24);
    CHECK(strstr(got, "\x1b[?1049h") && strstr(got, "\x1b[?25l") && strstr(got, "\x1b[?1006h") && strstr(got, "\x1b[?1004h"));
    CHECK(!(raw.c_lflag & (ICANON | ECHO | ISIG)));
    CHECK(!tb_tty_open(&w, &h)); /* already open */

    /* signals only set flags */
    raise(SIGWINCH);
    raise(SIGTERM);
    CHECK(tb_tty_winch == 1 && tb_tty_quit == 1);

    tb_tty_close();
    tb_tty_close(); /* idempotent */
    tcgetattr(STDIN_FILENO, &after);
    size_t n = slurp(master, got, sizeof got);
    CHECK(n == strlen(tb_tty_reset_string()) && strcmp(got, tb_tty_reset_string()) == 0);
    CHECK(strstr(got, "\x1b[?1049l") && strstr(got, "\x1b[?25h") && strstr(got, "\x1b[?1000l"));
    CHECK(after.c_lflag == before.c_lflag && after.c_iflag == before.c_iflag && after.c_oflag == before.c_oflag);

    /* a fatal signal restores the terminal too: a child crashes while open */
    pid_t pid = fork();
    if (pid == 0) {
        int cw, ch;
        if (!tb_tty_open(&cw, &ch)) _exit(2);
        raise(SIGSEGV);
        _exit(3);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    slurp(master, got, sizeof got);
    CHECK(strstr(got, "\x1b[?1049h") && strstr(got, "\x1b[?1049l"));
    tcgetattr(STDIN_FILENO, &after);
    CHECK(after.c_lflag == before.c_lflag);

    dup2(in0, STDIN_FILENO);
    dup2(out0, STDOUT_FILENO);
    close(in0);
    close(out0);
    close(slave);
    close(master);
    return check_result("test_tty");
}
