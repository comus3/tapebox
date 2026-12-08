/* kids: child processes of the terminal UI. Each runs with its output (stdout and stderr together) in a
 * pipe that the caller's poll loop watches, and its end is told by SIGCHLD through a signalfd, so nothing
 * here blocks the loop. Output is cut into lines (a line too long for the buffer is dropped whole).
 * A child has a caller-chosen id: starting a child under an id that is in use kills and reaps the older
 * one without telling anybody (a newer question replaces an older one). At most TB_KIDS children at once. */
#ifndef TB_KIDS_H
#define TB_KIDS_H

#include <stdbool.h>
#include <stddef.h>

#define TB_KIDS 12

struct pollfd;
typedef void (*tb_kid_line)(void *ctx, int id, const char *line);
/* status: the exit code, or 128 + the signal that ended it */
typedef void (*tb_kid_done)(void *ctx, int id, int status);

/* Blocks SIGCHLD for this process (children get an empty mask) and returns the signalfd to poll; -1 on error. */
int tb_kids_init(void);
/* Starts argv (looked up on PATH); stdin is /dev/null. Returns the output pipe's fd, -1 when it did not start
 * (no such program, too many children). */
int tb_kid_start(const char *const argv[], int id, tb_kid_line on_line, tb_kid_done on_done, void *ctx);
/* the same with stdin read from the file `input` (NULL: /dev/null) */
int tb_kid_start_in(const char *const argv[], int id, const char *input, tb_kid_line on_line, tb_kid_done on_done, void *ctx);
/* A child that outlives us (xdg-open handing a folder to a file manager): in a session of its own, its output
 * thrown away, not signalled at shutdown. Its end is still reported. Returns 0, -1 when it did not start. */
int tb_kid_start_detached(const char *const argv[], int id, tb_kid_done on_done, void *ctx);
bool tb_kid_running(int id);
/* the output pipes still open, for poll (POLLIN); returns how many were written (at most max) */
int tb_kids_fds(struct pollfd *out, int max);
/* fd of a child's pipe is readable (or hung up): reads and reports the lines */
void tb_kids_readable(int fd);
/* the signalfd is readable: reaps every child that has ended, after the rest of its output, and reports each */
void tb_kids_reap(void);
/* SIGKILL, reaped at once, no report */
void tb_kid_kill(int id);
/* SIGTERM: the child ends its own way and is reported through tb_kids_reap as usual */
void tb_kid_term(int id);
int tb_kids_running(void);
/* TERM to all, a second's grace, KILL to the rest; all reaped, nothing reported */
void tb_kids_shutdown(void);

#endif
