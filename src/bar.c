#include "bar.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

#include "conn.h"
#include "paths.h"

#define BAR_LINE 65536
/* the worst line: a 255-byte error of control characters is 6 bytes each once escaped, in the tooltip */
#define BAR_TEXT 4096
#define NEVER (-1e9)

void tb_bar_init(tb_bar_state *s)
{
    *s = (tb_bar_state){.state = TB_IDLE, .error_at = NEVER};
}

static double clock_of(const tb_bar_state *s, double now)
{
    double v = s->seconds;
    if (s->state == TB_RECORDING && now > s->at) v += now - s->at;
    return v;
}

void tb_bar_update(tb_bar_state *s, const char *line, double now)
{
    char name[16], kind[16], error[sizeof s->error];
    if (!tb_json_str(line, "state", name, sizeof name)) return;
    enum tb_state next;
    if (tb_streq(name, "idle")) next = TB_IDLE;
    else if (tb_streq(name, "recording")) next = TB_RECORDING;
    else if (tb_streq(name, "paused")) next = TB_PAUSED;
    else return;
    bool answer = tb_json_str(line, "re", kind, sizeof kind);
    if (answer) {
        double seconds = 0.0;
        if (next == TB_IDLE || !tb_json_num(line, "seconds", &seconds) || seconds < 0.0) seconds = 0.0;
        s->seconds = seconds;
        s->at = now;
    } else if (next != s->state) {
        if (s->state == TB_RECORDING && next == TB_PAUSED) s->seconds = clock_of(s, now);
        else if (next == TB_IDLE || s->state == TB_IDLE) s->seconds = 0.0;
        s->at = now;
    }
    s->state = next;
    /* the error is told once, when it first shows up: later events repeat it */
    if (!tb_json_str(line, "error", error, sizeof error)) error[sizeof error - 1] = '\0'; /* too long: cut */
    if (error[0] && !tb_streq(error, s->error)) s->error_at = answer ? NEVER : now;
    if (!error[0]) s->error_at = NEVER;
    tb_copy(s->error, sizeof s->error, error);
}

/* The engine left: idle again. An error it reported just before leaving is kept, and still shows for what
 * is left of its 10 seconds (a recording that ended badly is the very reason an engine may exit). */
void tb_bar_gone(tb_bar_state *s)
{
    char error[sizeof s->error];
    double error_at = s->error_at;
    tb_copy(error, sizeof error, s->error);
    tb_bar_init(s);
    tb_copy(s->error, sizeof s->error, error);
    s->error_at = error_at;
}

bool tb_bar_ticking(const tb_bar_state *s)
{
    return s->state == TB_RECORDING;
}

static bool error_shown(const tb_bar_state *s, double now)
{
    return s->error[0] && now - s->error_at < TB_BAR_ERROR_SECONDS;
}

void tb_bar_line(const tb_bar_state *s, double now, tb_buf *out)
{
    char clock[24], text[64], tip[sizeof s->error + 64];
    tb_clock(clock_of(s, now), clock, sizeof clock);
    switch (s->state) {
    case TB_RECORDING:
        snprintf(text, sizeof text, "● %s", clock);
        snprintf(tip, sizeof tip, "Tapebox: recording %s (middle click: stop)", clock);
        break;
    case TB_PAUSED:
        snprintf(text, sizeof text, "⏸ %s", clock);
        snprintf(tip, sizeof tip, "Tapebox: paused %s (middle click: stop)", clock);
        break;
    case TB_IDLE:
    default:
        snprintf(text, sizeof text, "●");
        snprintf(tip, sizeof tip, "Tapebox: not recording (middle click: record)");
        break;
    }
    bool err = error_shown(s, now);
    if (err) snprintf(tip, sizeof tip, "Tapebox: %s", s->error);
    const char *alt = tb_state_name(s->state);
    tb_buf_add(out, "{\"text\":");
    tb_buf_json(out, text);
    tb_buf_addf(out, ",\"alt\":\"%s\",\"class\":\"%s\",\"tooltip\":", alt, err ? "error" : alt);
    tb_buf_json(out, tip);
    tb_buf_add(out, "}\n");
}

/* ---- the program ---- */

static double mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

typedef struct {
    tb_bar_state st;
    char last[BAR_TEXT]; /* the line last printed: a line is printed only when it differs */
    bool write_failed;
    int retries; /* quick reconnect tries left after the run directory changed */
    int sig; /* a signalfd for SIGTERM, SIGINT, SIGPIPE: signals are blocked, so none can slip in between a check and a wait */
    bool quit;
} bar;

static void emit(bar *b, double now)
{
    char text[BAR_TEXT];
    tb_buf out;
    tb_buf_init(&out, text, sizeof text);
    tb_bar_line(&b->st, now, &out);
    if (out.overflow) { /* cannot happen with BAR_TEXT, but never leave the bar silent: a plain line */
        tb_buf_init(&out, text, sizeof text);
        tb_buf_add(&out, "{\"text\":\"●\",\"alt\":\"idle\",\"class\":\"error\",\"tooltip\":\"Tapebox: error\"}\n");
    }
    if (tb_streq(text, b->last)) return;
    tb_copy(b->last, sizeof b->last, text);
    if (fputs(text, stdout) == EOF || fflush(stdout) == EOF) b->write_failed = true;
}

/* how long until the shown text can change: the next whole second of the clock, the error's end */
static int next_wake_ms(const bar *b, double now)
{
    double wait = 1e9;
    if (tb_bar_ticking(&b->st)) {
        double c = clock_of(&b->st, now);
        wait = 1.0 - (c - floor(c));
    }
    if (error_shown(&b->st, now)) {
        double left = TB_BAR_ERROR_SECONDS - (now - b->st.error_at);
        if (left < wait) wait = left;
    }
    if (wait > 1e6) return -1;
    return (int)(wait * 1000.0) + 15;
}

static void drain(int ino)
{
    char buf[512];
    while (read(ino, buf, sizeof buf) > 0) {
    }
}

/* a signal that asks the bar to end is waiting on the signalfd */
static void check_signal(bar *b, const struct pollfd *p)
{
    if (p->revents & POLLIN) b->quit = true;
}

/* nothing listens: wait for the socket to appear (a file made in the run directory), a signal, or a while */
static void wait_for_engine(bar *b, int ino, int ms)
{
    struct pollfd p[2] = {{.fd = ino, .events = POLLIN}, {.fd = b->sig, .events = POLLIN}};
    if (poll(p, 2, ms) > 0) {
        if (p[0].revents & POLLIN) {
            drain(ino);
            b->retries = 3; /* the engine binds its socket before it listens: try again soon */
        }
        check_signal(b, &p[1]);
    }
}

/* one connection's life: false once it is over */
static void serve(bar *b, int fd)
{
    static char buf[BAR_LINE]; /* one line at a time; a longer one is dropped whole */
    size_t len = 0;
    bool dropping = false;
    while (!b->quit && !b->write_failed) {
        double now = mono();
        struct pollfd p[2] = {{.fd = fd, .events = POLLIN}, {.fd = b->sig, .events = POLLIN}};
        int r = poll(p, 2, next_wake_ms(b, now));
        now = mono();
        if (r < 0 && errno != EINTR) return;
        check_signal(b, &p[1]);
        if (b->quit) return;
        if (r > 0 && (p[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(fd, buf + len, sizeof buf - len);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return;
            size_t end = len + (size_t)n, start = 0;
            for (size_t i = len; i < end; i++) {
                if (buf[i] != '\n') continue;
                buf[i] = '\0';
                if (!dropping) tb_bar_update(&b->st, buf + start, now);
                dropping = false;
                start = i + 1;
            }
            len = end - start;
            memmove(buf, buf + start, len);
            if (len == sizeof buf) { /* no line break in a whole buffer */
                dropping = true;
                len = 0;
            }
        }
        emit(b, now);
    }
}

int tb_bar_main(void)
{
    static bar b;
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGPIPE);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    b.sig = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (b.sig < 0) {
        fputs("tapebox: cannot watch for signals\n", stderr);
        return 1;
    }
    char run_dir[TB_PATH];
    if (!tb_run_dir(run_dir, sizeof run_dir, true)) {
        fputs("tapebox: cannot make the run directory\n", stderr);
        return 1;
    }
    int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ino < 0 || inotify_add_watch(ino, run_dir, IN_CREATE) < 0) {
        fputs("tapebox: cannot watch the run directory\n", stderr);
        return 1;
    }
    tb_bar_init(&b.st);
    emit(&b, mono());
    while (!b.quit && !b.write_failed) {
        int fd = tb_conn_connect(run_dir);
        bool served = false;
        if (fd >= 0) {
            if (tb_conn_send(fd, "watch quiet\n")) {
                serve(&b, fd);
                served = true;
            }
            close(fd);
        }
        tb_bar_gone(&b.st);
        emit(&b, mono());
        /* never spawns the engine: it comes when somebody records. A connection that ended is retried soon
         * (the engine may be restarting); no engine at all: until its socket appears, or 5 s */
        int ms = served ? 200 : b.retries > 0 ? 200 : 5000;
        if (!served && b.retries > 0) b.retries--;
        if (!b.quit) wait_for_engine(&b, ino, ms);
    }
    return 0;
}
