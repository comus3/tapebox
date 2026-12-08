/* playit: plays a file through src/play.c the way the terminal UI does (one thread: poll the loop's fd,
 * iterate the loop when it is readable), for the end-to-end test.
 *   playit FILE         prints "loaded LENGTH", starts playing, then "pos P state S" every 100 ms
 * Commands on standard input, one per line: "seek S", "toggle", "stop", "quit". An error from the player is
 * printed as "error TEXT". Exits 1 when the file cannot be loaded, 0 on "quit" or end of input. */
#include <pipewire/pipewire.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "play.h"

static const char *state_name(enum tb_play_state s)
{
    return s == TB_PLAY_PLAYING ? "playing" : s == TB_PLAY_PAUSED ? "paused" : "stopped";
}

static bool command(tb_play *p, char *line)
{
    double v;
    if (strncmp(line, "quit", 4) == 0) return false;
    if (strncmp(line, "toggle", 6) == 0) tb_play_toggle(p);
    else if (strncmp(line, "stop", 4) == 0) tb_play_stop(p);
    else if (sscanf(line, "seek %lf", &v) == 1) tb_play_seek(p, v);
    return true;
}

int main(int argc, char **argv)
{
    char err[256];
    if (argc != 2) return 2;
    pw_init(&argc, &argv);
    struct pw_loop *loop = pw_loop_new(NULL);
    if (!loop) return 1;
    pw_loop_enter(loop);
    tb_play *p = tb_play_new(loop, err, sizeof err);
    if (!p) {
        printf("error %s\n", err);
        return 1;
    }
    if (!tb_play_load(p, argv[1], err, sizeof err)) {
        printf("error %s\n", err);
        tb_play_free(p);
        pw_loop_leave(loop);
        pw_loop_destroy(loop);
        pw_deinit();
        return 1;
    }
    printf("loaded %.3f\n", tb_play_len(p));
    fflush(stdout);
    tb_play_toggle(p);
    char line[128], in[128];
    size_t inlen = 0;
    bool run = true;
    struct timespec last = {0, 0};
    while (run) {
        struct pollfd fds[2] = {{.fd = pw_loop_get_fd(loop), .events = POLLIN}, {.fd = 0, .events = POLLIN}};
        poll(fds, 2, 100);
        if (fds[0].revents & POLLIN) pw_loop_iterate(loop, 0);
        if (fds[1].revents & (POLLIN | POLLHUP)) {
            ssize_t got = read(0, in + inlen, sizeof in - inlen - 1);
            if (got <= 0) run = false;
            else inlen += (size_t)got;
            char *nl;
            in[inlen] = '\0';
            while (run && (nl = strchr(in, '\n'))) {
                *nl = '\0';
                snprintf(line, sizeof line, "%s", in);
                run = command(p, line);
                inlen -= (size_t)(nl + 1 - in);
                memmove(in, nl + 1, inlen + 1);
            }
        }
        while (tb_play_error(p, err, sizeof err)) printf("error %s\n", err);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000 >= 100) {
            last = now;
            printf("pos %.3f state %s\n", tb_play_pos(p), state_name(tb_play_state(p)));
            fflush(stdout);
        }
    }
    tb_play_free(p);
    pw_loop_leave(loop);
    pw_loop_destroy(loop);
    pw_deinit();
    return 0;
}
