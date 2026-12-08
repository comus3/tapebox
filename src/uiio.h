/* uiio: writing a whole buffer to a terminal that may take it slowly. */
#ifndef TB_UIIO_H
#define TB_UIIO_H

#include <stdbool.h>
#include <stddef.h>

/* Writes all of s: false when the descriptor failed or took nothing for `give_up` seconds. A descriptor that
 * is not ready (EAGAIN) is waited for with poll, never spun on. The give-up only applies to a non-blocking
 * descriptor: on a blocking one (the terminal) a stalled reader blocks the write, and only a hangup (EIO) ends it. */
bool tb_write_all(int fd, const char *s, size_t n, double give_up);

#endif
