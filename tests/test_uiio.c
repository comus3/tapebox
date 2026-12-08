/* uiio: a whole buffer to a terminal that is slow, stopped or gone: it comes through, or fails, and never spins. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "uiio.h"

static double wall(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static double cpu(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    int p[2];
    CHECK(pipe(p) == 0);
    char small[100];
    memset(small, 'x', sizeof small);
    CHECK(tb_write_all(p[1], small, sizeof small, 0.5)); /* an empty pipe takes it */

    /* a full pipe, nobody reading: false after about the time given, and the process was waiting, not spinning */
    CHECK(fcntl(p[1], F_SETFL, fcntl(p[1], F_GETFL) | O_NONBLOCK) == 0);
    static char big[1 << 20];
    memset(big, 'y', sizeof big);
    double w0 = wall(), c0 = cpu();
    bool ok = tb_write_all(p[1], big, sizeof big, 0.4);
    double dw = wall() - w0, dc = cpu() - c0;
    CHECK(!ok);
    CHECK(dw >= 0.35 && dw < 1.5);
    CHECK(dc < 0.15); /* a busy loop on EAGAIN would burn the whole 0.4 s */

    /* a slow reader: the whole buffer comes through, though the pipe is full again and again */
    pid_t kid = fork();
    CHECK(kid >= 0);
    if (kid == 0) {
        close(p[1]);
        char buf[4096];
        size_t got = 0;
        ssize_t r;
        while ((r = read(p[0], buf, sizeof buf)) > 0) {
            got += (size_t)r;
            if (got > 100 + 65536 && got < 100 + 65536 + 8192) usleep(50000); /* stalls, then goes on */
        }
        _exit(got >= sizeof big ? 0 : 1);
    }
    CHECK(tb_write_all(p[1], big, sizeof big, 2.0));
    close(p[1]);
    close(p[0]);
    int status = 0;
    CHECK(waitpid(kid, &status, 0) == kid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* the reader is gone: a failure at once, not a wait */
    int q[2];
    CHECK(pipe(q) == 0);
    close(q[0]);
    w0 = wall();
    CHECK(!tb_write_all(q[1], small, sizeof small, 2.0) && wall() - w0 < 0.5);
    close(q[1]);
    CHECK(tb_write_all(-1, small, 1, 0.1) == false);
    CHECK(tb_write_all(1, small, 0, 0.1)); /* nothing to write is done */
    return check_result("test_uiio");
}
