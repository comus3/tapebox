/* kids: child processes in a poll loop (lines, exit codes, kill, replacement, shutdown). */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "kids.h"

typedef struct {
    char lines[8][128];
    int nlines;
    int done[8], ndone; /* the status of each finished child, by id */
    int done_id[8];
} seen;

static void on_line(void *ctx, int id, const char *line)
{
    seen *s = ctx;
    (void)id;
    if (s->nlines < 8) snprintf(s->lines[s->nlines++], sizeof s->lines[0], "%s", line);
}

static void on_done(void *ctx, int id, int status)
{
    seen *s = ctx;
    if (s->ndone < 8) {
        s->done[s->ndone] = status;
        s->done_id[s->ndone++] = id;
    }
}

/* the loop the UI runs: poll the signalfd and the children's pipes until `until` says stop or 5 s pass */
static void pump(int sfd, seen *s, int want_done)
{
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (s->ndone < want_done) {
        struct pollfd fds[10];
        fds[0] = (struct pollfd){.fd = sfd, .events = POLLIN};
        int n = 1 + tb_kids_fds(fds + 1, 9);
        poll(fds, (nfds_t)n, 100);
        if (fds[0].revents & POLLIN) tb_kids_reap();
        for (int i = 1; i < n; i++)
            if (fds[i].revents) tb_kids_readable(fds[i].fd);
        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (t1.tv_sec - t0.tv_sec > 5) return;
    }
}

int main(void)
{
    int sfd = tb_kids_init();
    CHECK(sfd >= 0);

    /* two lines, then the exit code */
    seen s = {0};
    const char *const two[] = {"sh", "-c", "echo a; echo b", NULL};
    CHECK(tb_kid_start(two, 1, on_line, on_done, &s) >= 0);
    pump(sfd, &s, 1);
    CHECK(s.nlines == 2 && strcmp(s.lines[0], "a") == 0 && strcmp(s.lines[1], "b") == 0);
    CHECK(s.ndone == 1 && s.done[0] == 0 && s.done_id[0] == 1);

    /* stderr is merged, a last line without a line break counts, the exit code comes through */
    memset(&s, 0, sizeof s);
    const char *const err[] = {"sh", "-c", "echo oops >&2; printf tail; exit 3", NULL};
    CHECK(tb_kid_start(err, 2, on_line, on_done, &s) >= 0);
    pump(sfd, &s, 1);
    CHECK(s.nlines == 2 && strcmp(s.lines[0], "oops") == 0 && strcmp(s.lines[1], "tail") == 0);
    CHECK(s.ndone == 1 && s.done[0] == 3);

    /* a program that is not there: a failure the caller sees at once or as exit 127 */
    memset(&s, 0, sizeof s);
    const char *const none[] = {"tapebox-no-such-program", NULL};
    int fd = tb_kid_start(none, 3, on_line, on_done, &s);
    if (fd >= 0) pump(sfd, &s, 1);
    CHECK(fd < 0 || (s.ndone == 1 && s.done[0] != 0));

    /* kill: the child is gone, reaped, and no finish is reported */
    memset(&s, 0, sizeof s);
    const char *const nap[] = {"sleep", "10", NULL};
    CHECK(tb_kid_start(nap, 4, on_line, on_done, &s) >= 0);
    CHECK(tb_kids_running() == 1);
    tb_kid_kill(4);
    CHECK(tb_kids_running() == 0 && s.ndone == 0);
    tb_kids_reap(); /* the signal that came with it changes nothing */
    CHECK(tb_kids_running() == 0);

    /* a newer child with the same id replaces the older one (killed, reaped, silent) */
    memset(&s, 0, sizeof s);
    CHECK(tb_kid_start(nap, 5, on_line, on_done, &s) >= 0);
    const char *const quick[] = {"sh", "-c", "echo new", NULL};
    CHECK(tb_kid_start(quick, 5, on_line, on_done, &s) >= 0);
    CHECK(tb_kids_running() == 1);
    pump(sfd, &s, 1);
    CHECK(s.nlines == 1 && strcmp(s.lines[0], "new") == 0 && s.ndone == 1 && s.done[0] == 0);

    /* TERM lets the child end its own way: the finish is reported, as 128 + the signal */
    memset(&s, 0, sizeof s);
    CHECK(tb_kid_start(nap, 6, on_line, on_done, &s) >= 0);
    tb_kid_term(6);
    pump(sfd, &s, 1);
    CHECK(s.ndone == 1 && s.done[0] == 128 + SIGTERM);

    /* stdin from a file */
    memset(&s, 0, sizeof s);
    char path[] = "/tmp/tb-kids-XXXXXX";
    int tmp = mkstemp(path);
    CHECK(tmp >= 0);
    CHECK(write(tmp, "from file\n", 10) == 10);
    close(tmp);
    const char *const cat[] = {"cat", NULL};
    CHECK(tb_kid_start_in(cat, 7, path, on_line, on_done, &s) >= 0);
    pump(sfd, &s, 1);
    CHECK(s.nlines == 1 && strcmp(s.lines[0], "from file") == 0);
    unlink(path);

    /* detached: its end is reported, its output is not ours, and it is running by its id */
    memset(&s, 0, sizeof s);
    const char *const five[] = {"sh", "-c", "echo lost; exit 5", NULL};
    CHECK(tb_kid_start_detached(five, 8, on_done, &s) == 0);
    CHECK(tb_kid_running(8) && !tb_kid_running(9));
    pump(sfd, &s, 1);
    CHECK(s.ndone == 1 && s.done[0] == 5 && s.nlines == 0 && !tb_kid_running(8));

    /* two detached children under different ids: the newer one does not kill the older (xdg-open twice) */
    memset(&s, 0, sizeof s);
    const char *const brief[] = {"sleep", "0.3", NULL};
    CHECK(tb_kid_start_detached(brief, 2000, on_done, &s) == 0);
    CHECK(tb_kid_start_detached(brief, 2001, on_done, &s) == 0);
    CHECK(tb_kid_running(2000) && tb_kid_running(2001));
    pump(sfd, &s, 2);
    CHECK(s.ndone == 2 && s.done[0] == 0 && s.done[1] == 0); /* both ended by themselves, neither was killed */

    /* no more than TB_KIDS at once; the next one is refused */
    memset(&s, 0, sizeof s);
    for (int i = 0; i < TB_KIDS; i++) CHECK(tb_kid_start(nap, 10 + i, on_line, on_done, &s) >= 0);
    CHECK(tb_kid_start(nap, 30, on_line, on_done, &s) < 0);
    CHECK(tb_kids_running() == TB_KIDS);

    /* shutdown ends and reaps all of them, quietly */
    tb_kids_shutdown();
    CHECK(tb_kids_running() == 0 && s.ndone == 0);
    CHECK(waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD); /* nothing of ours is left to reap */
    return check_result("test_kids");
}
