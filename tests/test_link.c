/* uilink: lines cut out of a stream, a line too long, the end of the stream and the back-off. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "check.h"
#include "uilink.h"

static char got[16][128];
static int ngot;

static void on_line(void *ctx, const char *line, size_t len)
{
    (void)ctx;
    if (ngot < 16) snprintf(got[ngot++], sizeof got[0], "%.*s", (int)len, line);
}

static void feed(int fd, const char *text)
{
    CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
}

int main(void)
{
    /* the engine it starts for a run directory nobody listens in is `true`: never a real one */
    setenv("TAPEBOX_BIN", "/bin/true", 1);
    static tb_elink l;
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    tb_elink_init(&l, "/nonexistent-run-dir");
    CHECK(l.fd == -1 && tb_elink_next(&l) == 0.0);
    l.fd = sv[0];
    l.up_since = 10.0;
    CHECK(tb_elink_next(&l) < 0);

    /* a line in two reads, then two lines in one */
    feed(sv[1], "{\"a\":1}\n{\"b\"");
    CHECK(tb_elink_read(&l, 10.1, on_line, NULL));
    CHECK(ngot == 1 && strcmp(got[0], "{\"a\":1}") == 0);
    feed(sv[1], ":2}\nx\n");
    CHECK(tb_elink_read(&l, 10.2, on_line, NULL));
    CHECK(ngot == 3 && strcmp(got[1], "{\"b\":2}") == 0 && strcmp(got[2], "x") == 0);

    /* a line longer than the buffer is dropped whole, the next one is read */
    static char big[TB_ELINK_BUF + 100];
    memset(big, 'z', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    ngot = 0;
    for (size_t at = 0; at < sizeof big - 1; at += 20000) {
        size_t n = sizeof big - 1 - at < 20000 ? sizeof big - 1 - at : 20000;
        CHECK(write(sv[1], big + at, n) == (ssize_t)n);
        CHECK(tb_elink_read(&l, 10.3, on_line, NULL));
    }
    feed(sv[1], "\nafter\n");
    CHECK(tb_elink_read(&l, 10.4, on_line, NULL));
    CHECK(ngot == 1 && strcmp(got[0], "after") == 0);

    /* the end of the stream: what came before it is still read, then the line is lost and a try is scheduled */
    ngot = 0;
    feed(sv[1], "last\n");
    close(sv[1]);
    CHECK(tb_elink_read(&l, 10.5, on_line, NULL)); /* the line first... */
    CHECK(!tb_elink_read(&l, 10.5, on_line, NULL)); /* ...then the end, on the next look */
    CHECK(ngot == 1 && strcmp(got[0], "last") == 0);
    CHECK(l.fd == -1);
    /* it had been up for under a second only: the next try waits longer */
    CHECK(tb_elink_next(&l) > 10.5 + 0.3);
    double first = tb_elink_next(&l) - 10.5;
    CHECK(first <= 0.41);

    /* nobody listens: each failed try waits longer, up to 3 s, and an engine is not started every time */
    double now = 20.0, gap = 0.0;
    for (int i = 0; i < 10; i++) {
        CHECK(!tb_elink_connect(&l, now));
        gap = tb_elink_next(&l) - now;
        CHECK(gap >= 0.19 && gap <= 3.01);
        now = tb_elink_next(&l);
    }
    CHECK(gap > 2.9);
    CHECK(l.spawns >= 1 && l.spawns <= 3);
    /* before the time has come nothing is tried */
    int spawns = l.spawns;
    CHECK(!tb_elink_connect(&l, now - 0.01) && l.spawns == spawns);
    /* sending with the line down is refused, and does not break anything */
    CHECK(!tb_elink_send(&l, now, "status"));

    /* an engine stopped on purpose that someone else started again: once the line is up, a later crash may
     * start one again (no_spawn is only for the time nobody listens) */
    char dir[] = "/tmp/test_link.XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s/engine.sock", dir);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(srv >= 0 && bind(srv, (const struct sockaddr *)&addr, sizeof addr) == 0 && listen(srv, 4) == 0);
    static tb_elink m;
    tb_elink_init(&m, dir);
    m.no_spawn = true;
    CHECK(tb_elink_connect(&m, 1.0) && m.fd >= 0);
    CHECK(!m.no_spawn);
    tb_elink_close(&m);
    close(srv);
    unlink(addr.sun_path);
    rmdir(dir);
    return check_result("test_link");
}
