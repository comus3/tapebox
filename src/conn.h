/* conn: the engine's socket, for every program that talks to it. */
#ifndef TB_CONN_H
#define TB_CONN_H

#include <stdbool.h>
#include <stddef.h>

/* a connection to RUN_DIR/engine.sock (close-on-exec), -1 when nobody listens */
int tb_conn_connect(const char *run_dir);
/* the whole text, or false (the peer went away; never raises SIGPIPE) */
bool tb_conn_send(int fd, const char *text);

/* where the tapebox program is: see conn.c (the UI runs its children with it too) */
void tb_conn_program(char *out, size_t n);
/* Starts `tapebox engine` as a process of its own (double fork, setsid: it outlives whoever started it), its
 * output appended to RUN_DIR/engine.log. true when it was started (not that it is ready: connect after). */
bool tb_conn_spawn_engine(const char *run_dir);

#endif
