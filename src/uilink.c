#include "uilink.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "conn.h"

#define BACKOFF_MIN 0.2
#define BACKOFF_MAX 3.0
#define SPAWN_EVERY 10.0 /* an engine that dies at once is not started again and again */
#define STABLE 1.0       /* a line that held this long counts as a good one */

void tb_elink_init(tb_elink *l, const char *run_dir)
{
    memset(l, 0, sizeof *l);
    tb_copy(l->run_dir, sizeof l->run_dir, run_dir);
    l->fd = -1;
    l->backoff = BACKOFF_MIN;
    l->last_spawn = -1e9;
}

void tb_elink_close(tb_elink *l)
{
    if (l->fd >= 0) close(l->fd);
    l->fd = -1;
    l->len = 0;
    l->skip = false;
}

/* the line is lost: close it, and try again later, slower when it did not hold */
static void lost(tb_elink *l, double now)
{
    bool held = l->fd >= 0 && now - l->up_since >= STABLE;
    l->last_held = held;
    tb_elink_close(l);
    l->backoff = held ? BACKOFF_MIN : (l->backoff * 2 > BACKOFF_MAX ? BACKOFF_MAX : l->backoff * 2);
    l->retry_at = now + (held ? BACKOFF_MIN : l->backoff);
}

void tb_elink_drop(tb_elink *l, double now)
{
    lost(l, now);
}

void tb_elink_allow_spawn(tb_elink *l, double now)
{
    l->no_spawn = false;
    l->last_spawn = -1e9;
    l->backoff = BACKOFF_MIN;
    if (l->fd < 0) l->retry_at = now;
}

double tb_elink_next(const tb_elink *l)
{
    return l->fd >= 0 ? -1.0 : l->retry_at;
}

bool tb_elink_connect(tb_elink *l, double now)
{
    if (l->fd >= 0 || now < l->retry_at) return false;
    int fd = tb_conn_connect(l->run_dir);
    if (fd < 0) {
        if (l->no_spawn) { /* stopped on purpose: only look now and then whether one came back */
            l->retry_at = now + 1.0;
            return false;
        }
        /* nobody listens: start an engine (the window is one over it), then try again soon */
        if (now - l->last_spawn >= SPAWN_EVERY) {
            l->last_spawn = now;
            l->spawn_failed = !tb_conn_spawn_engine(l->run_dir);
            l->spawns++;
        }
        l->retry_at = now + l->backoff;
        l->backoff = l->backoff * 2 > BACKOFF_MAX ? BACKOFF_MAX : l->backoff * 2;
        return false;
    }
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    l->fd = fd;
    l->len = 0;
    l->skip = false;
    l->up_since = now;
    l->spawns = 0;
    l->spawn_failed = false;
    l->no_spawn = false; /* an engine is back (someone started it): a later crash may start one again */
    if (!tb_conn_send(fd, "watch\n")) {
        lost(l, now);
        return false;
    }
    return true;
}

bool tb_elink_read(tb_elink *l, double now, tb_elink_line on_line, void *ctx)
{
    if (l->fd < 0) return false;
    bool gone = false;
    ssize_t n;
    do n = recv(l->fd, l->buf + l->len, sizeof l->buf - 1 - l->len, MSG_DONTWAIT);
    while (n < 0 && errno == EINTR);
    if (n == 0 || (n < 0 && errno != EAGAIN)) gone = true;
    if (n > 0) l->len += (size_t)n;
    /* whole lines first (what came before the end of the stream still counts) */
    size_t start = 0;
    char *nl;
    while ((nl = memchr(l->buf + start, '\n', l->len - start)) != NULL) {
        size_t end = (size_t)(nl - l->buf);
        if (l->skip)
            l->skip = false;
        else if (on_line) {
            l->buf[end] = '\0';
            on_line(ctx, l->buf + start, end - start);
        }
        start = end + 1;
    }
    memmove(l->buf, l->buf + start, l->len - start);
    l->len -= start;
    if (l->len >= sizeof l->buf - 1) { /* longer than any line we know: dropped to its end */
        l->len = 0;
        l->skip = true;
    }
    if (gone) {
        lost(l, now);
        return false;
    }
    return true;
}

bool tb_elink_send(tb_elink *l, double now, const char *request)
{
    if (l->fd < 0) return false;
    char line[512];
    int len = snprintf(line, sizeof line, "%s\n", request);
    if (len < 0 || (size_t)len >= sizeof line) return false;
    if (!tb_conn_send(l->fd, line)) {
        lost(l, now);
        return false;
    }
    return true;
}
