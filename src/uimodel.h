/* uimodel: what the terminal UI knows, apart from the screen: the engine's state and level lines read into
 * plain structs, the fader law, meter ballistics, history rings and the echo hold. Pure and allocation-free:
 * every buffer is a fixed field, and a hostile line is cut to fit, never overflows. */
#ifndef TB_UIMODEL_H
#define TB_UIMODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "conf.h"
#include "status.h"
#include "util.h"

#define TB_UI_APPS 64
#define TB_UI_SOURCES 32

/* the engine's app keys: "feeding" is true when it has streams running ("streams" > 0) */
typedef struct {
    char id[96], label[96], channel[8];
    bool on_mic, pinned, feeding;
} tb_ui_app;
typedef struct {
    char name[256], label[128];
    bool is_default;
} tb_ui_source;
typedef struct {
    float volume;
    bool mute;
    int feeding;
} tb_ui_chan;
typedef struct {
    enum tb_state state;
    char file[TB_PATH], last[TB_PATH], error[512], folder[TB_PATH], format[8], language[16];
    double seconds;
    int rate;
    int pid; /* the engine's process (0: not said) */
    uint64_t dropped;
    bool listening, stems, limiter, transcribe, call_auto, mic_present;
    float master;
    tb_ui_chan ch[3]; /* mic, call, other */
    char mic_source[256], mic_label[128];
    char formats[4][8];
    int nformats;
    tb_ui_source sources[TB_UI_SOURCES];
    int nsources;
    tb_ui_app apps[TB_UI_APPS];
    int napps;
} tb_ui_state;
typedef struct {
    float in[3][2], out[2], gr;
    double t;
} tb_ui_levels; /* dB as the "lv" line says */

/* Reads one line the engine sent. 's': a state (an "ev":"state" event or an answer with "state"; the fields
 * it names are set, "sources"/"apps"/"formats" are replaced when present); 'l': levels; 0: anything else, or a
 * line that is not whole JSON (then st and lv stay as they were). */
char tb_ui_parse(const char *line, size_t len, tb_ui_state *st, tb_ui_levels *lv);

/* the faders: 0..0.1 is off..-40 dB, 0.1..0.75 is -40..0 dB, 0.75..1 is 0..+12 dB */
float tb_fader_to_db(float pos);
float tb_db_to_fader(float db);
float tb_snap_db(float db); /* what a fader sends: tenths of a dB, and 0 dB is easy to hit */
float tb_meter_fill(float db); /* -54..0 dBFS -> 0..1 */

/* One meter bar. Zero-initialise it. */
typedef struct {
    float level, peak;
    double peak_at;
    bool clip; /* >= -0.1 dBFS seen; stays until the caller clears it */
    double at;
    bool seen;
} tb_ballistic;
void tb_ballistic_feed(tb_ballistic *b, float db, double now);

typedef struct {
    float v[512];
    int head, n;
} tb_hist; /* ring, newest last; zero-initialise */
void tb_hist_push(tb_hist *h, float v);
float tb_hist_at(const tb_hist *h, int i_from_oldest); /* 0 outside 0..n-1 */

/* A control the user just moved keeps its own value on screen for a moment, so the engine's older echo does not
 * make it jump back. */
typedef struct {
    char key[32];
    double until;
} tb_hold;
void tb_hold_touch(tb_hold *h, const char *key, double now);
bool tb_hold_active(const tb_hold *h, const char *key, double now);

#endif
