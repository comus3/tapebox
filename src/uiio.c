#include "uiio.h"

#include <errno.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

bool tb_write_all(int fd, const char *s, size_t n, double give_up)
{
    double stop = now() + give_up;
    while (n > 0) {
        ssize_t r = write(fd, s, n);
        if (r > 0) {
            s += r;
            n -= (size_t)r;
            stop = now() + give_up; /* it moves: the time is for a stall, not for the whole buffer */
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) {
            double left = stop - now();
            if (left <= 0.0) return false;
            struct pollfd p = {.fd = fd, .events = POLLOUT};
            (void)poll(&p, 1, (int)(left * 1000.0) + 1);
            continue;
        }
        return false;
    }
    return true;
}
