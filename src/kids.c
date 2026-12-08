#include "kids.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <spawn.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LINE_CAP 16384

typedef struct {
    bool used;
    pid_t pid;
    int fd, id;
    char line[LINE_CAP];
    size_t len;
    bool skip; /* the rest of a line that did not fit */
    bool detached;
    tb_kid_line on_line;
    tb_kid_done on_done;
    void *ctx;
} kid;

/* The one child table of the process: SIGCHLD and the signalfd are the process's, so is this. */
static kid table[TB_KIDS];
static int sfd = -1;

int tb_kids_init(void)
{
    if (sfd >= 0) return sfd;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &set, NULL) != 0) return -1;
    sfd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
    return sfd;
}

static kid *by_id(int id)
{
    for (int i = 0; i < TB_KIDS; i++)
        if (table[i].used && table[i].id == id) return &table[i];
    return NULL;
}

static void close_pipe(kid *k)
{
    if (k->fd >= 0) close(k->fd);
    k->fd = -1;
}

static void free_slot(kid *k)
{
    close_pipe(k);
    k->used = false;
}

static void end_line(kid *k)
{
    k->line[k->len] = '\0';
    if (k->on_line) k->on_line(k->ctx, k->id, k->line);
    k->len = 0;
}

/* everything the pipe holds now; the end of the stream closes it */
static void drain(kid *k)
{
    char buf[4096];
    while (k->fd >= 0) {
        ssize_t n = read(k->fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return;
        if (n <= 0) {
            if (k->len > 0 && !k->skip) end_line(k); /* a last line without its line break */
            k->len = 0;
            k->skip = false;
            close_pipe(k);
            return;
        }
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n') {
                if (k->skip)
                    k->skip = false;
                else
                    end_line(k);
                k->len = 0;
            } else if (!k->skip) {
                if (k->len + 1 < LINE_CAP) {
                    k->line[k->len++] = c;
                } else {
                    k->skip = true; /* too long to be anything we know: dropped to its end */
                    k->len = 0;
                }
            }
        }
    }
}

/* The spawn itself: stdin from `input`, stdout and stderr into `out_fd` (the child's end). 0 or an errno. */
static int spawn_with(const char *const argv[], const char *input, int out_fd, bool detached, pid_t *pid)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    int rc = posix_spawn_file_actions_init(&fa);
    if (rc != 0) return rc;
    rc = posix_spawnattr_init(&attr);
    if (rc != 0) {
        posix_spawn_file_actions_destroy(&fa);
        return rc;
    }
    sigset_t none, dfl;
    sigemptyset(&none);
    sigemptyset(&dfl);
    sigaddset(&dfl, SIGPIPE); /* the UI ignores it (a closed pipe is an error to it); a child expects the default */
    rc = posix_spawn_file_actions_addopen(&fa, 0, input ? input : "/dev/null", O_RDONLY, 0);
    if (rc == 0) rc = posix_spawn_file_actions_adddup2(&fa, out_fd, 1);
    if (rc == 0) rc = posix_spawn_file_actions_adddup2(&fa, out_fd, 2);
    /* what the signalfd needs blocked here must not be blocked there; our handlers are reset by exec */
    if (rc == 0) rc = posix_spawnattr_setsigmask(&attr, &none);
    if (rc == 0) rc = posix_spawnattr_setsigdefault(&attr, &dfl);
    if (rc == 0) rc = posix_spawnattr_setflags(&attr, (short)(POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | (detached ? POSIX_SPAWN_SETSID : 0)));
    /* posix_spawn takes char *const[] for historical reasons and never writes through it */
    if (rc == 0) rc = posix_spawnp(pid, argv[0], &fa, &attr, (char *const *)(uintptr_t)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    return rc;
}

static int start(const char *const argv[], int id, const char *input, bool detached, tb_kid_line on_line, tb_kid_done on_done, void *ctx)
{
    if (by_id(id)) tb_kid_kill(id);
    kid *k = NULL;
    for (int i = 0; i < TB_KIDS && !k; i++)
        if (!table[i].used) k = &table[i];
    if (!k) {
        errno = EAGAIN;
        return -1;
    }
    int rd = -1, wr = -1;
    if (detached) {
        wr = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (wr < 0) return -1;
    } else {
        int p[2];
        if (pipe2(p, O_CLOEXEC | O_NONBLOCK) != 0) return -1;
        rd = p[0];
        wr = p[1];
        /* the child's end of the pipe stays blocking: only ours is polled */
        int fl = fcntl(wr, F_GETFL);
        if (fl >= 0) fcntl(wr, F_SETFL, fl & ~O_NONBLOCK);
    }
    pid_t pid = 0;
    int rc = spawn_with(argv, input, wr, detached, &pid);
    close(wr);
    if (rc != 0) {
        if (!detached) close(rd);
        errno = rc;
        return -1;
    }
    memset(k, 0, sizeof *k);
    k->used = true;
    k->pid = pid;
    k->fd = rd;
    k->detached = detached;
    k->id = id;
    k->on_line = on_line;
    k->on_done = on_done;
    k->ctx = ctx;
    return k->fd >= 0 ? k->fd : 0;
}

int tb_kid_start_in(const char *const argv[], int id, const char *input, tb_kid_line on_line, tb_kid_done on_done, void *ctx)
{
    return start(argv, id, input, false, on_line, on_done, ctx);
}

int tb_kid_start(const char *const argv[], int id, tb_kid_line on_line, tb_kid_done on_done, void *ctx)
{
    return start(argv, id, NULL, false, on_line, on_done, ctx);
}

int tb_kid_start_detached(const char *const argv[], int id, tb_kid_done on_done, void *ctx)
{
    return start(argv, id, NULL, true, NULL, on_done, ctx);
}

bool tb_kid_running(int id)
{
    return by_id(id) != NULL;
}

int tb_kids_fds(struct pollfd *out, int max)
{
    int n = 0;
    for (int i = 0; i < TB_KIDS && n < max; i++) {
        if (!table[i].used || table[i].fd < 0) continue;
        out[n++] = (struct pollfd){.fd = table[i].fd, .events = POLLIN};
    }
    return n;
}

void tb_kids_readable(int fd)
{
    for (int i = 0; i < TB_KIDS; i++)
        if (table[i].used && table[i].fd == fd) {
            drain(&table[i]);
            return;
        }
}

static int exit_code(int status)
{
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

void tb_kids_reap(void)
{
    if (sfd >= 0) {
        struct signalfd_siginfo si;
        while (read(sfd, &si, sizeof si) == (ssize_t)sizeof si) {
        }
    }
    /* signals coalesce: one wake-up may stand for several children, so every child is asked */
    for (int i = 0; i < TB_KIDS; i++) {
        kid *k = &table[i];
        if (!k->used) continue;
        int status;
        pid_t r;
        do r = waitpid(k->pid, &status, WNOHANG);
        while (r < 0 && errno == EINTR);
        if (r == 0) continue;
        drain(k); /* what it wrote before it ended comes before the report */
        close_pipe(k);
        tb_kid_done done = k->on_done;
        void *ctx = k->ctx;
        int id = k->id;
        k->used = false; /* free before the callback: it may start another child */
        if (done) done(ctx, id, r < 0 ? 1 : exit_code(status));
    }
}

static void reap_blocking(kid *k)
{
    int status;
    while (waitpid(k->pid, &status, 0) < 0 && errno == EINTR) {
    }
    free_slot(k);
}

void tb_kid_kill(int id)
{
    kid *k = by_id(id);
    if (!k) return;
    kill(k->pid, SIGKILL);
    reap_blocking(k);
}

void tb_kid_term(int id)
{
    kid *k = by_id(id);
    if (k) kill(k->pid, SIGTERM);
}

int tb_kids_running(void)
{
    int n = 0;
    for (int i = 0; i < TB_KIDS; i++) n += table[i].used ? 1 : 0;
    return n;
}

void tb_kids_shutdown(void)
{
    for (int i = 0; i < TB_KIDS; i++) { /* a detached child goes its own way */
        if (table[i].used && table[i].detached) free_slot(&table[i]);
        else if (table[i].used) kill(table[i].pid, SIGTERM);
    }
    /* up to 3 s of grace: a share child may be flushing ffmpeg and must remove its temp folder before it ends */
    for (int tries = 0; tries < 150 && tb_kids_running() > 0; tries++) {
        for (int i = 0; i < TB_KIDS; i++) {
            kid *k = &table[i];
            int status;
            if (k->used && waitpid(k->pid, &status, WNOHANG) != 0) free_slot(k);
        }
        if (tb_kids_running() > 0) {
            const struct timespec nap = {0, 20 * 1000 * 1000};
            nanosleep(&nap, NULL);
        }
    }
    for (int i = 0; i < TB_KIDS; i++)
        if (table[i].used) {
            kill(table[i].pid, SIGKILL);
            reap_blocking(&table[i]);
        }
}
