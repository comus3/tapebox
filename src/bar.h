/* bar: `tapebox bar`, a status bar module (waybar, return-type json): one JSON line per change of what is shown. */
#ifndef TB_BAR_H
#define TB_BAR_H

#include <stdbool.h>

#include "status.h"
#include "util.h"

#define TB_BAR_ERROR_SECONDS 10.0

/* What the bar knows. The clock: `seconds` was true at monotonic time `at` and runs on only while recording.
 * (The engine's state events carry no time, so the clock is seeded by the answer to the watch, then kept here.) */
typedef struct {
    enum tb_state state;
    double seconds;
    double at;
    char error[256];
    double error_at; /* when the error was first seen (a very old time: never flashed) */
} tb_bar_state;

void tb_bar_init(tb_bar_state *s);
/* One line the engine sent: the answer to the watch ("re": seeds the clock, no error flash) or a state event
 * ("ev": a recording that starts begins at 0, a pause freezes the clock). Other lines are ignored. */
void tb_bar_update(tb_bar_state *s, const char *line, double now);
/* the engine is gone: nothing is recording */
void tb_bar_gone(tb_bar_state *s);
/* one JSON object and a line break */
void tb_bar_line(const tb_bar_state *s, double now, tb_buf *out);
bool tb_bar_ticking(const tb_bar_state *s); /* true while recording: the text changes by itself */
int tb_bar_main(void);

#endif
