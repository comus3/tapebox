/* status: what the engine says, as the JSON line programs read and as the text people read. */
#ifndef TB_STATUS_H
#define TB_STATUS_H

#include <stdbool.h>
#include <stdint.h>

#include "conf.h"
#include "route.h"
#include "util.h"

enum tb_state { TB_IDLE = 0, TB_RECORDING = 1, TB_PAUSED = 2 };

typedef struct {
    const char *version;
    long pid;          /* of the engine */
    enum tb_state state;
    const char *file;  /* being written, "" when idle */
    const char *last;  /* the last finished recording, "" none yet */
    double seconds;    /* recorded so far */
    int rate;          /* of the sound system (0: not known yet) */
    uint64_t dropped;  /* frames lost because the disk did not follow */
    const char *error; /* why the last recording ended badly, "" */
    bool listening;    /* the inputs are plugged in (somebody watches, or a recording runs) */
    bool format_ok[TB_FMT_COUNT];
    const tb_settings *set;
    const tb_plan *plan;
} tb_status;

const char *tb_state_name(enum tb_state s);
/* One JSON object, no line break. kind: "re" (the answer to request `what`) or "ev" (an event named `what`). */
void tb_status_json(const tb_status *st, const char *kind, const char *what, bool ok, const char *msg, tb_buf *b);
void tb_status_text(const tb_status *st, tb_buf *b);

typedef struct {
    float in[TB_NCH][2]; /* linear peaks, before the faders */
    float out[2];
    float reduction;     /* linear gain of the limiter, 1 = none */
    double seconds;
} tb_levels;
void tb_levels_json(const tb_levels *lv, tb_buf *b);

#endif
