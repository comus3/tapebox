/* uilink: the terminal UI's line to the engine: connect (starting the engine when none runs), read lines,
 * send requests, and come back by itself after the engine went away, slower each time (0.2 s up to 3 s).
 * It never blocks and never loops on its own: the owner asks again at tb_elink_next(). */
#ifndef TB_ELINK_H
#define TB_ELINK_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

#define TB_ELINK_BUF 65536 /* the longest line kept: a state with 64 apps and 32 sources fits */

typedef struct {
    char run_dir[TB_PATH];
    int fd; /* -1: down */
    char buf[TB_ELINK_BUF];
    size_t len;
    bool skip; /* the rest of a line that did not fit */
    double retry_at, backoff, up_since, last_spawn;
    int spawns;          /* engines started since the last time the line was up */
    bool spawn_failed;   /* the last attempt could not even start an engine */
    bool last_held;      /* the line that was lost last had held for a while (it was a good one) */
    bool no_spawn;       /* only look for an engine, never start one (the user stopped it): see tb_elink_allow_spawn */
} tb_elink;

typedef void (*tb_elink_line)(void *ctx, const char *line, size_t len);

void tb_elink_init(tb_elink *l, const char *run_dir);
void tb_elink_close(tb_elink *l);
/* When the line is down and the time has come: connects (starting an engine at most every 10 s when nobody
 * listens) and asks `watch`. true when the line just came up. */
bool tb_elink_connect(tb_elink *l, double now);
/* Reads what has arrived and calls `on_line` for each whole line. false when the line was lost (it is closed,
 * the next try is scheduled). */
bool tb_elink_read(tb_elink *l, double now, tb_elink_line on_line, void *ctx);
/* the line is dropped by the owner (an engine that does not answer): like a lost one */
void tb_elink_drop(tb_elink *l, double now);
/* the next request may start an engine again, and the line tries at once */
void tb_elink_allow_spawn(tb_elink *l, double now);
/* one request line (a line break is added); false when it could not go (the line is then lost like in read) */
bool tb_elink_send(tb_elink *l, double now, const char *request);
/* when to call tb_elink_connect again; < 0 while the line is up */
double tb_elink_next(const tb_elink *l);

#endif
