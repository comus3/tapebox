/* uiview: the terminal UI's screen: the layout for a given size and every panel (header, deck with its
 * cassette, mix, mixer, recordings, transcript, footer, popups). It only draws: everything it shows comes
 * in through a tb_view of plain values and pointers (the owner, ui.c, fills it), and it never reads a file.
 * Drawing allocates nothing, so a frame is cheap enough for 30 per second. */
#ifndef TB_UIVIEW_H
#define TB_UIVIEW_H

#include <stdbool.h>

#include "cassette.h"
#include "recs.h"
#include "term.h"
#include "transcript.h"
#include "uilayout.h"
#include "uires.h"
#include "uimodel.h"


enum tb_focus { TB_FOCUS_DECK, TB_FOCUS_STRIP, TB_FOCUS_LIST, TB_FOCUS_TRANSCRIPT };
enum tb_edit_kind { TB_E_NONE, TB_E_NAME, TB_E_RENAME, TB_E_FOLDER, TB_E_SPEAKER };
enum tb_popup_kind { TB_POP_NONE, TB_POP_MIC, TB_POP_APPS, TB_POP_FORMATS, TB_POP_LANGUAGE, TB_POP_HELP, TB_POP_CONFIRM_DELETE, TB_POP_CONVERT, TB_POP_SHARE, TB_POP_SHARED, TB_POP_CONFIRM_TRANSCRIBE };

/* the channels of the mixer, in the order of the strips */
enum { TB_STRIP_MIC, TB_STRIP_CALL, TB_STRIP_OTHER, TB_STRIP_OUT, TB_STRIPS };

/* Everything the drawing reads. Plain values and pointers: nothing here is owned by the view. Fields marked
 * (rw) are adjusted by the drawing so the selection stays on screen. */
typedef struct tb_view {
    const tb_ui_state *st;
    const tb_ballistic *bal;    /* TB_STRIPS meters: mic, call, other, recording (dB) */
    const tb_ballistic (*bal2)[2]; /* the same per side (left, right) for the wide strips; NULL: only bal */
    float gr_db;                /* limiter gain reduction now, dB, >= 0 */
    const tb_hist *mix;         /* the output peaks, 0..1 (tb_meter_fill of the dB), scrolling */
    const tb_hist *mix_rec;     /* same length: 1 where it went into the file, 0 where it was only heard */
    const tb_hist *spark;       /* TB_STRIPS sparklines of the last ~10 s, 0..1 */
    const char *name;           /* the name for the next recording ("" = automatic) */

    const tb_recs *recs;
    int sel, scroll;            /* selected recording; first visible row (rw) */
    const char *listen;         /* the channel played for a recording with channel files: mix/mic/call/other */
    const float *peaks;         /* the selected recording's peaks 0..1, n of them (NULL/0: none yet) */
    int npeaks;
    bool playing, play_paused;  /* the player holds the selected recording */
    double pos, len;            /* its position and length in seconds */

    const tb_transcript *tr;    /* the selected recording's transcript, NULL = none */
    int tr_scroll, tr_sel;      /* first visible line (rw), the line the player is at / the cursor (-1 none) */
    bool auto_tr;               /* every new recording is written down by itself (T) */
    int scribe_pct;             /* the transcriber's progress 0..100, -1 = none running */
    const char *scribe_msg;
    bool tr_live;               /* tr is the live transcript, still being written: dim, newest line in view */
    int live_behind;            /* s, -1 unknown */
    bool scribe_finishing;      /* the full pass runs over what the live pass wrote */

    enum tb_focus focus;
    int strip;                  /* the focused strip */
    enum tb_edit_kind edit;     /* an inline field is open */
    const char *edit_text;
    int edit_cursor;            /* byte offset into edit_text */
    enum tb_popup_kind popup;
    int popup_sel;              /* the selected item (help: the first visible line) */

    const char *message;        /* the message line, shown until `until` */
    bool is_error;
    double until, now;          /* same clock */
    bool connected;             /* false: "engine gone, reconnecting" */
    bool engine_stopped;        /* not connected because the engine was stopped on purpose: "press r to start" */
    bool mic_silent;            /* recording, and the microphone has heard nothing for a while */
    const char *home;           /* $HOME: paths under it are shown as ~/... */
    const char *confirm_name;   /* the recording the delete / transcribe-again popup is about */
    bool live_row;              /* a recording is being made: the list's first row is it (not in recs) */
    bool live_sel;              /* ... and the box shows its live view: that row is the selected one */
    double live_secs;           /* how long it is so far */
    float angle;                /* the cassette's reels, from tb_cassette_advance */
    long long free_bytes;       /* free space of the folder, < 0 unknown */
    const tb_res *res;          /* the resource panel's numbers (NULL: none yet) */
    const char *share_page;     /* the page share made ("" none): the shared popup offers to open it */
} tb_view;

/* hit regions recorded while drawing, for the mouse. Index meanings:
 *   BUTTON: 0 rec, 1 pause, 2 stop, 3 format, 4 channel files, 5 limiter, 6 clear the clip mark of strip 10+i, 7 microphone picker
 *   FADER / MUTE: the strip; REC_ROW: the recording's index, -1 for the recording being made; WAVE: 0 (x gives the seek)
 *   SPEAKER: the speaker; TLINE: the transcript line; POPUP_ITEM: the item; TAB: the tab 0..3
 * Later regions lie on top of earlier ones. While a popup is open, a NONE region covers the screen under it. */
enum tb_hit_kind { TB_H_NONE, TB_H_BUTTON, TB_H_FADER, TB_H_MUTE, TB_H_REC_ROW, TB_H_WAVE, TB_H_SPEAKER, TB_H_TLINE, TB_H_POPUP_ITEM, TB_H_TAB };
typedef struct {
    tb_rect r;
    enum tb_hit_kind kind;
    int index;
} tb_hit;
typedef struct {
    tb_hit h[256];
    int n;
    tb_rect clip; /* where the panel being drawn may take clicks: regions are cut to it (set by the drawing) */
} tb_hits;

/* Draws the whole screen into t's back grid (the caller clears it first and calls tb_term_frame after). */
void tb_view_draw(tb_term *t, const tb_layout *l, tb_view *v, tb_hits *hits);
bool tb_hits_find(const tb_hits *hits, int x, int y, tb_hit *out);

/* the languages the picker offers (index = the popup item): code and name */
int tb_lang_count(void);
const char *tb_lang_code(int i);
const char *tb_lang_name(int i);

#endif
