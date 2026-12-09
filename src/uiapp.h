/* uiapp: everything tapebox-ui knows at run time, in one struct that the program's files share (ui.c: the
 * loop, the engine's messages and the screen; uiact.c: keys, mouse, fields and popups, what is sent to the
 * engine; uirecs.c: the recordings, the player, the transcript and the child processes). One thread; the
 * struct and every buffer in it are made once at start. Not for other programs. */
#ifndef TB_UIAPP_H
#define TB_UIAPP_H

#include <stdbool.h>
#include <stdint.h>

#include "cassette.h"
#include "kids.h"
#include "play.h"
#include "recs.h"
#include "term.h"
#include "tinput.h"
#include "transcript.h"
#include "uilink.h"
#include "uimodel.h"
#include "uires.h"
#include "uiview.h"

/* the ids of the child processes (at most one of each kind at a time) */
enum { KID_PEAKS = 1, KID_INFO, KID_SCRIBE, KID_CONVERT, KID_TRASH, KID_NAME, KID_CLIP, KID_SHARE, KID_COUNT };
#define KID_OPEN_BASE 1000 /* xdg-open: every call has an id of its own (none replaces, none is killed); ids from here up */

#define TB_PEAK_BINS 600
#define TB_PEAK_CACHE 8
#define TB_LEN_CACHE 4096
#define TB_EDIT_CAP 480
#define TB_HOLDS 16
#define TB_SAY_FOR 9.0
#define TB_INFO_BATCH 64
#define TB_MIC_MAX (TB_UI_SOURCES - 2) /* the devices the picker shows: "default" and "none" come with them */

typedef struct {
    uint64_t h; /* of the path */
    double mtime;
    long long size;
    double seconds;
} tb_len_entry;

typedef struct {
    uint64_t h;
    double mtime;
    long long size;
    int n;
    float v[TB_PEAK_BINS];
} tb_peak_entry;

typedef struct {
    uint64_t h; /* a file whose waveform could not be made, as it was: not asked again until it changes */
    double mtime;
    long long size;
} tb_peak_bad;
#define TB_PEAK_BAD 16

typedef struct tb_uiapp {
    /* where we are */
    char run_dir[TB_PATH], prog[TB_PATH], home[TB_PATH];
    double now;
    bool quit;
    int dump_fd; /* TAPEBOX_UI_TEST: the screen as text goes here after every frame (-1: off) */

    /* the screen */
    tb_term term;
    tb_layout layout;
    tb_hits hits;
    tb_input in;
    int w, h, tab;
    bool need_frame;
    double last_frame, last_input, active_until, last_level;
    char *dump;
    size_t dump_cap;

    /* the engine */
    tb_elink link;
    tb_ui_state st, prev, vst, eng; /* what it says (eng: the engine's own last word, before the holds); scratch for the echo hold; what the microphone picker shows */
    tb_ui_levels lv;
    tb_ballistic bal[TB_STRIPS];
    tb_ballistic bal2[TB_STRIPS][2]; /* per side, for the wide strips */
    double mic_quiet_since; /* recording and the mic below -60 dBFS since then (0: not) */
    bool mic_silent;        /* ... for 5 s: the warning is up */
    tb_hist mix, mix_rec, spark[TB_STRIPS];
    float gr_db;
    tb_hold holds[TB_HOLDS];
    struct {
        bool pending;
        double last;
        float db;
    } fader[TB_STRIPS];
    char error_said[512];
    bool had_link, engine_said, eng_valid;
    bool link_was_up, state_seen; /* the line was up (loss is handled once); the engine has said its state since */
    char pending[480];           /* a request made while the engine was stopped: sent when it is back */

    /* the resource panel: sampled once a second while it is on screen */
    tb_res res;
    double res_at;
    long clk_tck, page_size;

    /* what is on screen */
    tb_view view;
    char name[128];
    char msg[256];
    bool msg_err;
    double msg_until;
    int strip;
    enum tb_focus focus;
    enum tb_edit_kind edit;
    char edit_text[TB_EDIT_CAP];
    int edit_cursor;
    enum tb_popup_kind popup;
    int popup_sel;
    int drag_strip;
    tb_rect drag_r;
    double click_at;
    char click_path[TB_PATH]; /* the recording the last click on a row selected: a double-click is on the same one */
    bool ask_remember;
    char ask_name[96];
    char act_path[TB_PATH]; /* the recording the open field or popup is about: it acts on this, not on the selection */
    char ask_path[TB_PATH]; /* the same, for the voice question */

    /* the recordings */
    tb_recs recs;
    char sel_path[TB_PATH], select_next[TB_PATH], listen_path[TB_PATH];
    int listen;             /* 0 the whole recording, 1.. its channel files */
    int inotify, watch_wd;
    double watch_try; /* when to look again for a folder that was not there to watch */
    char watched[TB_PATH];
    bool scan_dirty;
    double scan_at, free_at;
    long long free_bytes;
    tb_len_entry lens[TB_LEN_CACHE];
    int len_next;
    tb_peak_entry peaks[TB_PEAK_CACHE];
    tb_peak_bad bad[TB_PEAK_BAD];
    int bad_next;
    int peak_next, peak_cur; /* the slot being shown (-1 none) */
    uint64_t peak_req_h;
    char peak_req_path[TB_PATH]; /* the file the waveform was last asked of */
    double peak_req_mtime;
    long long peak_req_size;
    double peak_retry_at; /* a young file's waveform failed: ask again then (0 none) */
    int info_progress;
    bool copying;
    int trash_stage, trash_index;
    char trash_extra[2][TB_PATH], trash_name[256], convert_to[TB_PATH];

    /* the player */
    struct pw_loop *loop;
    tb_play *play;
    char loaded[TB_PATH];

    /* the transcript of the selected recording */
    tb_transcript tr;
    bool have_tr;
    char tr_path[TB_PATH], speaker_for[24];
    double tr_mtime;
    long long tr_size;            /* with the mtime, what tells a transcript file rewritten (a live one is, often) */
    int tr_sel;
    char scribe_for[TB_PATH];     /* the recording our own transcriber child works on */
    int scribe_pct;
    char scribe_msg[96], scribe_rec[TB_PATH], kid_last[KID_COUNT][256], clip_path[TB_PATH], speaker_msg[128];
    char share_page[TB_PATH], share_path[TB_PATH]; /* the HTML made ("" none); the path "Copy the path" gives (the HTML, else the first file made) */
    int clip_stage;                                  /* which clipboard tool is being tried */
    bool clip_is_path;                               /* the clipboard text is a share path, not the transcript */
    char clip_tmp[TB_PATH];                          /* the temp file holding that path while a tool reads it */
    double popup_ignore_until;                       /* keys are ignored in a popup that opened by itself, until then */
    char share_name[256];                          /* the recording being shared (for the progress line) */
    double share_t0;                               /* when it started (0: none) */
    bool share_warn, share_stopping;               /* something was skipped for a reason that matters; the user asked it to stop */
    char share_said[480];                           /* what the child's JSON line said, for the message line */
    long scribe_pid;
    double scribe_at;
    bool scribe_seen;
    bool tr_live, scribe_finishing; /* the box shows the live transcript (maybe none yet); the full pass runs over a live one */
    bool scribe_live;             /* the transcriber at work follows a recording while it is made (scribe_rec) */
    int live_behind;              /* seconds the live transcript is behind the recording, -1 unknown */
    char picked_during[TB_PATH];  /* the recording being made when the user last picked one: its own transcript shows */
    char scribe_fail[200];        /* a "failed" seen while its process lived on: told if it leaves without doing better */
} tb_uiapp;

double tbui_clock(void);
bool tbui_write_all(int fd, const char *s, size_t n);
void tbui_say(tb_uiapp *a, const char *text, bool error);
/* the box shows the live transcript of the recording being made (not the selected one): an action on "the
 * transcript" is told to wait instead of acting on the selected recording's (true then) */
bool tbui_live_wait(tb_uiapp *a);
void tbui_sayf(tb_uiapp *a, bool error, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* uiact.c */
void tbui_on_key(tb_uiapp *a, const tb_event *ev);
void tbui_on_mouse(tb_uiapp *a, const tb_event *ev);
void tbui_hold(tb_uiapp *a, const char *key);
void tbui_release_holds(tb_uiapp *a); /* a hold that ran out: the engine's value comes back */
void tbui_keep_held(tb_uiapp *a, const tb_ui_state *before);
void tbui_flush_faders(tb_uiapp *a);
double tbui_fader_deadline(const tb_uiapp *a); /* < 0: nothing waits */
bool tbui_send(tb_uiapp *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void tbui_set_tab(tb_uiapp *a, int tab);
/* the state the screen shows: the engine's, or while the microphone picker is open, with its extra lines */
const tb_ui_state *tbui_view_state(tb_uiapp *a);

/* uirecs.c */
bool tbui_recs_start(tb_uiapp *a);
void tbui_recs_stop(tb_uiapp *a);
void tbui_folder_changed(tb_uiapp *a);
void tbui_scan_soon(tb_uiapp *a);
void tbui_scan_tick(tb_uiapp *a);       /* the coalesced rescan and the free space, when their time has come */
double tbui_recs_deadline(const tb_uiapp *a); /* < 0: nothing waits */
void tbui_inotify_readable(tb_uiapp *a);
void tbui_player_tick(tb_uiapp *a);
void tbui_scribe_tick(tb_uiapp *a);
void tbui_select(tb_uiapp *a, int idx);
/* while recording: the recording being made has a row of its own at the top of the list (it is not in recs: the
 * scan leaves out what is being written). Selecting it (click, or Up above the newest) shows its live transcript. */
void tbui_select_live(tb_uiapp *a);
bool tbui_live_row(const tb_uiapp *a);      /* a recording is being made: the list has its row */
bool tbui_live_selected(const tb_uiapp *a); /* ... and it is the selected one (tbui_current is NULL then) */
void tbui_play_toggle(tb_uiapp *a);
void tbui_play_stop(tb_uiapp *a);
void tbui_seek_by(tb_uiapp *a, double seconds);
double tbui_play_len(const tb_uiapp *a);
void tbui_seek_fraction(tb_uiapp *a, double fraction);
void tbui_play_line(tb_uiapp *a, int line);
void tbui_listen_cycle(tb_uiapp *a);
const char *tbui_listen_name(const tb_uiapp *a);
const tb_rec *tbui_current(const tb_uiapp *a); /* the selected recording; NULL when none or when the live row is selected */
const tb_rec *tbui_find(const tb_uiapp *a, const char *path); /* NULL: it is gone */
void tbui_rename(tb_uiapp *a, const char *path, const char *name);
void tbui_delete(tb_uiapp *a, const char *path);
void tbui_convert(tb_uiapp *a, const char *format);
void tbui_share(tb_uiapp *a, const char *path, unsigned kinds); /* kinds: TB_SHARE_* or 0 for all; runs `PROG share PATH --json [...]` on KID_SHARE */
void tbui_share_open(tb_uiapp *a);       /* xdg-open share_page */
void tbui_share_folder(tb_uiapp *a);     /* xdg-open the folder of share_path */
void tbui_share_copy_path(tb_uiapp *a);  /* the clipboard (wl-copy, xclip, else OSC 52) with share_path */
void tbui_transcribe(tb_uiapp *a);                    /* the selected recording; on the live row: see tbui_transcribe_live */
void tbui_transcribe_path(tb_uiapp *a, const char *path); /* write that recording down (the caller has asked the user when it had a transcript) */
void tbui_transcribe_live(tb_uiapp *a);               /* t on the row of the recording being made: never touches another recording */
void tbui_transcribe_stop(tb_uiapp *a);
void tbui_transcript_copy(tb_uiapp *a);
void tbui_transcript_open(tb_uiapp *a);
void tbui_speaker_rename(tb_uiapp *a, const char *path, const char *id, const char *name, bool remember);
void tbui_open_folder(tb_uiapp *a);
int tbui_pw_fd(const tb_uiapp *a);
void tbui_pw_iterate(tb_uiapp *a);

#endif
