/* tapebox-ui: a window over the engine, in the terminal: meters, faders, the cassette, the recordings with
 * playback, the transcript. One thread; everything waits in one ppoll (keys, the engine's socket, the
 * recordings folder, the player's PipeWire loop, child processes), and the next frame is due at the next
 * deadline: 30 per second while something moves (the animated logo counts), 4 while nothing does, none
 * while the terminal looks away and nothing records. The files: ui.c the loop, the engine's messages and the screen; uiact.c keys, mouse,
 * fields, popups and sends; uirecs.c recordings, player, transcript, children; uilink.c the socket. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "paths.h"
#include "conn.h"
#include "uiio.h"
#include "tty.h"
#include "uiapp.h"

#define FRAME_FAST (1.0 / 30.0)
#define FRAME_SLOW 0.25
#define ESC_WAIT 0.025
#define LINK_HUNG 3.0 /* connected, and no state line since: the engine hangs */
#define AUDIBLE_DB (-60.0f)
#define ACTIVE_TAIL 3.5 /* the meters take this long to settle after the last sound */
#define RES_EVERY 1.0   /* the resource panel's sampling */

double tbui_clock(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---------------------------------------------------------------- the engine's messages */

/* a message for the message line: the folder left out of file names, a capital first letter */
static void tidy_msg(const tb_uiapp *a, const char *in, char *out, size_t n)
{
    char folder[TB_PATH + 2];
    tb_copy(out, n, in);
    size_t fl = strlen(a->st.folder);
    while (fl > 1 && a->st.folder[fl - 1] == '/') fl--;
    if (fl > 0 && fl < sizeof folder - 2) {
        memcpy(folder, a->st.folder, fl);
        folder[fl] = '/';
        folder[fl + 1] = '\0';
        char *at;
        while ((at = strstr(out, folder)) != NULL) memmove(at, at + fl + 1, strlen(at + fl + 1) + 1);
    }
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
}

#define MIC_SILENT_DB (-60.0f)
#define MIC_SILENT_FOR 5.0
#define MIC_WARNING "The microphone hears nothing: press M to pick another"

/* recording while the microphone's own level stays under -60 dBFS for 5 s: a warning that stays until sound comes */
static void watch_mic(tb_uiapp *a, float mic_db)
{
    if (a->st.state != TB_RECORDING || mic_db >= MIC_SILENT_DB) {
        a->mic_quiet_since = 0.0;
        if (a->mic_silent) {
            a->mic_silent = false;
            if (tb_streq(a->msg, MIC_WARNING)) a->msg[0] = '\0';
            a->need_frame = true;
        }
        return;
    }
    if (a->mic_quiet_since <= 0.0) a->mic_quiet_since = a->now;
    if (!a->mic_silent && a->now - a->mic_quiet_since >= MIC_SILENT_FOR) {
        a->mic_silent = true;
        tbui_say(a, MIC_WARNING, true);
        a->msg_until = a->now + 86400.0; /* it stays while the silence does */
    }
}

static void on_levels(tb_uiapp *a)
{
    const tb_ui_levels *lv = &a->lv;
    bool audible = false;
    for (int i = 0; i < 3; i++) {
        float db = fmaxf(lv->in[i][0], lv->in[i][1]);
        float vol = a->st.ch[i].volume;
        /* the levels come before the faders: what is shown is what goes on from there (muted: still moving) */
        float shown = vol <= TB_VOL_MIN ? TB_DB_FLOOR : db + vol;
        tb_ballistic_feed(&a->bal[i], shown, a->now);
        for (int side = 0; side < 2; side++)
            tb_ballistic_feed(&a->bal2[i][side], vol <= TB_VOL_MIN ? TB_DB_FLOOR : lv->in[i][side] + vol, a->now);
        tb_hist_push(&a->spark[i], tb_meter_fill(shown));
        audible = audible || shown > AUDIBLE_DB;
    }
    float out = fmaxf(lv->out[0], lv->out[1]);
    tb_ballistic_feed(&a->bal[TB_STRIP_OUT], out, a->now);
    for (int side = 0; side < 2; side++) tb_ballistic_feed(&a->bal2[TB_STRIP_OUT][side], lv->out[side], a->now);
    watch_mic(a, fmaxf(lv->in[TB_STRIP_MIC][0], lv->in[TB_STRIP_MIC][1]));
    tb_hist_push(&a->spark[TB_STRIP_OUT], tb_meter_fill(out));
    tb_hist_push(&a->mix, tb_meter_fill(out));
    tb_hist_push(&a->mix_rec, a->st.state == TB_RECORDING ? 1.0f : 0.0f);
    audible = audible || out > AUDIBLE_DB;
    float gr = -lv->gr; /* the limiter's gain in dB is zero or under */
    a->gr_db = !(gr > 0.0f) ? 0.0f : gr > 40.0f ? 40.0f : gr;
    if (a->st.state != TB_IDLE && lv->t >= 0.0) a->st.seconds = lv->t; /* the state events say 0: the clock is here */
    a->last_level = a->now;
    if (audible) a->active_until = a->now + ACTIVE_TAIL;
    if (a->now < a->active_until || a->st.state != TB_IDLE) a->need_frame = true;
}

static void on_state(tb_uiapp *a, const char *line)
{
    tb_ui_state *st = &a->st;
    const tb_ui_state *prev = &a->prev;
    char word[16];
    bool is_ev = tb_json_str(line, "ev", word, sizeof word);
    bool is_re = tb_json_str(line, "re", word, sizeof word);
    if (is_ev && prev->state != TB_IDLE && st->state != TB_IDLE) st->seconds = prev->seconds; /* events say 0 */
    a->eng = *st;
    a->eng_valid = true;
    tbui_keep_held(a, prev);
    if (is_re) {
        bool ok = true;
        char msg[320], shown[320];
        (void)tb_json_bool(line, "ok", &ok);
        msg[0] = '\0';
        (void)tb_json_str(line, "msg", msg, sizeof msg);
        tidy_msg(a, msg, shown, sizeof shown);
        if (!ok) {
            if (shown[0]) tbui_say(a, shown, true);
            else tbui_sayf(a, true, "The engine refused: %s", word);
        } else if (shown[0] && (tb_streq(word, "start") || tb_streq(word, "stop") || tb_streq(word, "toggle"))) {
            tbui_say(a, shown, false);
        }
    }
    if (st->error[0] && !tb_streq(st->error, a->error_said)) {
        char shown[512];
        tidy_msg(a, st->error, shown, sizeof shown);
        tbui_say(a, shown, true);
    }
    tb_copy(a->error_said, sizeof a->error_said, st->error);
    if (prev->state != TB_IDLE && st->state == TB_IDLE) { /* a recording ended: show it, and the name is used up */
        a->name[0] = '\0';
        if (st->last[0]) tb_copy(a->select_next, sizeof a->select_next, st->last);
        tbui_scan_soon(a);
    } else if (prev->state != st->state || !tb_streq(prev->file, st->file)) {
        tbui_scan_soon(a);
    }
    if (!tb_streq(prev->folder, st->folder)) tbui_folder_changed(a);
    a->need_frame = true;
}

static void on_engine_line(void *ctx, const char *line, size_t len)
{
    tb_uiapp *a = ctx;
    /* the 25 level lines a second take the short way: no copy of the state */
    if (len > 10 && strncmp(line, "{\"ev\":\"lv\"", 10) == 0) {
        if (tb_ui_parse(line, len, NULL, &a->lv) == 'l') on_levels(a);
        return;
    }
    memcpy(&a->prev, &a->st, sizeof a->st); /* what we showed: a held control keeps it */
    if (tb_ui_parse(line, len, &a->st, &a->lv) == 's') {
        a->state_seen = true;
        on_state(a, line);
    }
}

static void link_lost(tb_uiapp *a)
{
    /* an engine that was up for a while and let go while nothing was recorded was stopped (`tapebox quit`): it
     * is not started again behind the user's back, the next request does that. A loss mid-recording is a crash. */
    if (a->state_seen && a->link.last_held && a->st.state == TB_IDLE) a->link.no_spawn = true;
    a->st.pid = 0; /* the next engine says its own: an old pid (maybe reused by now) is not sampled meanwhile */
    memset(a->bal, 0, sizeof a->bal); /* the meters stand still: nothing is coming in */
    memset(a->bal2, 0, sizeof a->bal2);
    a->mic_quiet_since = 0.0;
    a->mic_silent = false;
    a->gr_db = 0.0f;
    a->need_frame = true;
}

/* ---------------------------------------------------------------- the screen */

/* All of it, or false when the terminal fails or hangs up. stdout is blocking, so the one second give-up of
 * tb_write_all only applies if it was made non-blocking */
bool tbui_write_all(int fd, const char *s, size_t n)
{
    return tb_write_all(fd, s, n, 1.0);
}

static bool player_has(const tb_uiapp *a)
{
    return a->play && a->loaded[0] && tb_streq(a->loaded, a->listen_path);
}

/* the transcript line the player is at: the last one that has started */
static int line_at(const tb_uiapp *a, double pos)
{
    int at = -1;
    for (size_t i = 0; a->have_tr && i < a->tr.nlines; i++) {
        if (a->tr.lines[i].start > pos) break;
        at = (int)i;
    }
    return at;
}

static void fill_view(tb_uiapp *a)
{
    tb_view *v = &a->view;
    v->st = tbui_view_state(a);
    v->bal = a->bal;
    v->bal2 = (const tb_ballistic (*)[2])a->bal2;
    v->mic_silent = a->mic_silent;
    v->home = a->home;
    v->engine_stopped = a->link.fd < 0 && a->link.no_spawn;
    {
        const tb_rec *t = a->act_path[0] ? tbui_find(a, a->act_path) : NULL;
        v->confirm_name = t ? t->name : NULL;
    }
    v->gr_db = a->gr_db;
    v->mix = &a->mix;
    v->mix_rec = &a->mix_rec;
    v->spark = a->spark;
    v->name = a->name;
    v->recs = &a->recs;
    v->live_row = tbui_live_row(a);
    v->live_sel = tbui_live_selected(a);
    v->live_secs = a->st.seconds;
    v->listen = tbui_listen_name(a);
    const tb_peak_entry *pk = a->peak_cur >= 0 ? &a->peaks[a->peak_cur] : NULL;
    v->peaks = pk ? pk->v : NULL;
    v->npeaks = pk ? pk->n : 0;
    enum tb_play_state ps = player_has(a) ? tb_play_state(a->play) : TB_PLAY_STOPPED;
    v->playing = ps != TB_PLAY_STOPPED;
    v->play_paused = ps == TB_PLAY_PAUSED;
    v->pos = v->playing ? tb_play_pos(a->play) : 0.0;
    v->len = player_has(a) ? tbui_play_len(a) : 0.0;
    v->tr = a->have_tr ? &a->tr : NULL;
    v->tr_sel = v->playing && a->focus != TB_FOCUS_TRANSCRIPT ? line_at(a, v->pos) : a->tr_sel;
    v->auto_tr = a->st.transcribe;
    v->scribe_pct = a->scribe_pct;
    v->scribe_msg = a->scribe_msg;
    v->tr_live = a->tr_live; /* with no transcript yet: a follower listens, nothing written down so far */
    v->live_behind = a->live_behind;
    v->scribe_finishing = a->scribe_finishing;
    v->focus = a->focus;
    v->strip = a->strip;
    v->edit = a->edit;
    v->edit_text = a->edit_text;
    v->edit_cursor = a->edit_cursor;
    v->popup = a->popup;
    v->share_page = a->share_page;
    v->popup_sel = a->popup_sel;
    v->message = a->msg;
    v->is_error = a->msg_err;
    v->until = a->msg_until;
    v->now = a->now;
    v->connected = a->link.fd >= 0;
    v->free_bytes = a->free_bytes;
    v->res = &a->res;
}

/* ---------------------------------------------------------------- the resource panel */

/* a small /proc file into buf; false when it cannot be read (the process is gone) */
static bool read_small(const char *path, char *buf, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t got;
    do got = read(fd, buf, n - 1);
    while (got < 0 && errno == EINTR);
    close(fd);
    if (got <= 0) return false;
    buf[got] = '\0';
    return true;
}

static void sample_proc(tb_uiapp *a, int which, int pid)
{
    char path[64], text[1024];
    unsigned long long ticks = 0;
    long long pages = 0;
    bool ok = false;
    if (pid > 0) {
        snprintf(path, sizeof path, "/proc/%d/stat", pid);
        ok = read_small(path, text, sizeof text) && tb_proc_stat_ticks(text, &ticks);
        snprintf(path, sizeof path, "/proc/%d/statm", pid);
        ok = ok && read_small(path, text, sizeof text) && tb_proc_statm_rss(text, &pages);
    }
    long page = a->page_size > 0 ? a->page_size : 4096;
    if (pages > LLONG_MAX / page) pages = LLONG_MAX / page; /* a /proc that lies cannot overflow the product */
    tb_res_proc_feed(&a->res.proc[which], pid, ok, ticks, pages * page, a->now, a->clk_tck);
}

/* once a second, while the panel is seen: the three processes and the growth of the file being written */
static void sample_res(tb_uiapp *a)
{
    if (!a->layout.shown[TB_P_RES] || a->now < a->res_at) return;
    a->res_at = a->now + RES_EVERY;
    sample_proc(a, TB_RES_ENGINE, a->link.fd >= 0 ? a->st.pid : 0);
    sample_proc(a, TB_RES_UI, (int)getpid());
    sample_proc(a, TB_RES_SCRIBE, a->scribe_seen && a->scribe_pid > 1 && a->scribe_pid < 1 << 30 ? (int)a->scribe_pid : 0);
    struct stat sb;
    bool writing = a->st.state != TB_IDLE && a->st.file[0] && stat(a->st.file, &sb) == 0;
    tb_res_disk_feed(&a->res, writing, a->st.state == TB_PAUSED, writing ? (long long)sb.st_size : 0, a->now);
    a->need_frame = true;
}

/* TAPEBOX_UI_TEST: the screen as plain text, rows joined by line breaks, a form feed at the end */
static void dump_screen(tb_uiapp *a)
{
    size_t o = 0;
    for (int y = 0; y < a->h; y++) {
        for (int x = 0; x < a->w; x++) {
            const char *ch = a->term.front.cells[(size_t)y * (size_t)a->w + (size_t)x].ch;
            size_t n = strnlen(ch, 4);
            if (n == 0 || o + n + 4 > a->dump_cap) continue; /* the right half of a wide character is empty */
            memcpy(a->dump + o, ch, n);
            o += n;
        }
        if (y + 1 < a->h && o + 2 < a->dump_cap) a->dump[o++] = '\n';
    }
    if (o + 1 < a->dump_cap) a->dump[o++] = '\f';
    (void)tbui_write_all(a->dump_fd, a->dump, o);
}

static void draw_frame(tb_uiapp *a)
{
    double dt = a->last_frame > 0.0 ? a->now - a->last_frame : FRAME_FAST;
    dt = dt < 0.0 ? 0.0 : dt > 0.1 ? 0.1 : dt;
    const tb_ballistic *out = &a->bal[TB_STRIP_OUT];
    float level = out->seen ? tb_meter_fill(out->level) : 0.0f;
    a->view.angle = tb_cassette_advance(a->view.angle, level, a->st.state, dt, a->now);
    fill_view(a);
    tb_layout_compute(&a->layout, a->w, a->h, a->tab);
    tb_term_clear(&a->term);
    tb_view_draw(&a->term, &a->layout, &a->view, &a->hits);
    size_t n = tb_term_frame(&a->term);
    if (!tbui_write_all(STDOUT_FILENO, a->term.out, n)) a->term.full = true; /* a frame that did not go out: all again */
    if (a->dump_fd >= 0 && a->dump) dump_screen(a);
    a->last_frame = a->now;
    a->need_frame = false;
}

static void resize(tb_uiapp *a)
{
    int w, h;
    if (!tb_tty_size(&w, &h) || (w == a->w && h == a->h)) return;
    if (!tb_term_resize(&a->term, w, h)) return;
    a->w = w;
    a->h = h;
    if (a->dump_fd >= 0) {
        size_t cap = (size_t)w * (size_t)h * 4 + (size_t)h + 8;
        char *d = realloc(a->dump, cap);
        if (d) {
            a->dump = d;
            a->dump_cap = cap;
        }
    }
    a->need_frame = true;
}

/* ---------------------------------------------------------------- input */

static void dispatch(tb_uiapp *a, const tb_event *ev)
{
    if (ev->key == TB_K_FOCUS_IN) { /* back from elsewhere: the whole screen again, in case it was spoiled */
        a->term.full = true;
        a->need_frame = true;
    } else if (ev->key == TB_K_FOCUS_OUT) {
        /* nothing: a tiled window that looks away is still on screen, so frames go on */
    } else if (ev->key == TB_K_MOUSE) {
        tbui_on_mouse(a, ev);
    } else {
        tbui_on_key(a, ev);
    }
}

static void process_events(tb_uiapp *a, bool flush)
{
    tb_event ev;
    while (!a->quit && tb_input_next(&a->in, &ev, flush)) dispatch(a, &ev);
}

static void read_input(tb_uiapp *a)
{
    unsigned char buf[128];
    size_t room = sizeof a->in.buf - a->in.len;
    if (room == 0) { /* a sequence that never ends: let it go */
        process_events(a, true);
        a->in.len = 0;
        return;
    }
    ssize_t n = read(STDIN_FILENO, buf, room < sizeof buf ? room : sizeof buf);
    if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) { /* the terminal is gone */
        a->quit = true;
        return;
    }
    if (n < 0) return;
    tb_input_feed(&a->in, buf, (size_t)n);
    a->last_input = a->now;
    process_events(a, false);
}

/* ---------------------------------------------------------------- the loop */

/* something on screen moves: the meters after a sound, a recording, the player, an animated logo */
static bool moving(const tb_uiapp *a)
{
    if (a->st.state != TB_IDLE || a->now < a->active_until) return true;
    if (tb_layout_animated(&a->layout)) return true;
    return a->play && tb_play_state(a->play) == TB_PLAY_PLAYING;
}

static double soonest(double a, double b)
{
    return a < 0.0 ? b : b < 0.0 ? a : a < b ? a : b;
}

/* when the loop must wake up next (absolute time); < 0: only an event will do */
static double next_wake(const tb_uiapp *a)
{
    double t = -1.0;
    t = soonest(t, a->last_frame + (a->need_frame || moving(a) ? FRAME_FAST : FRAME_SLOW));
    t = soonest(t, tb_elink_next(&a->link));
    if (a->link.fd >= 0 && !a->state_seen) t = soonest(t, a->link.up_since + LINK_HUNG);
    t = soonest(t, tbui_fader_deadline(a));
    t = soonest(t, tbui_recs_deadline(a));
    if (a->in.len > 0) t = soonest(t, a->last_input + ESC_WAIT);
    if (a->msg[0] && a->msg_until > a->now) t = soonest(t, a->msg_until);
    if (a->layout.shown[TB_P_RES]) t = soonest(t, a->res_at);
    return t;
}

static int run_loop(tb_uiapp *a, int sfd, const sigset_t *wait_mask)
{
    while (!a->quit && !tb_tty_quit) {
        a->now = tbui_clock();
        double wake = next_wake(a);
        struct timespec ts, *tsp = NULL;
        if (wake >= 0.0) {
            double wait = wake - a->now;
            wait = wait < 0.0 ? 0.0 : wait > 3600.0 ? 3600.0 : wait;
            ts.tv_sec = (time_t)wait;
            ts.tv_nsec = (long)((wait - (double)ts.tv_sec) * 1e9);
            tsp = &ts;
        }
        struct pollfd fds[5 + TB_KIDS];
        fds[0] = (struct pollfd){.fd = STDIN_FILENO, .events = POLLIN};
        fds[1] = (struct pollfd){.fd = sfd, .events = POLLIN};
        fds[2] = (struct pollfd){.fd = a->link.fd, .events = POLLIN};
        fds[3] = (struct pollfd){.fd = a->inotify, .events = POLLIN};
        fds[4] = (struct pollfd){.fd = tbui_pw_fd(a), .events = POLLIN};
        int n = 5 + tb_kids_fds(fds + 5, TB_KIDS);
        /* the signals are only let in here: one that comes between two looks cannot be missed */
        int rc = ppoll(fds, (nfds_t)n, tsp, wait_mask);
        a->now = tbui_clock();
        if (rc < 0 && errno != EINTR) break; /* ppoll itself failing: nothing sane to wait on */
        if (tb_tty_quit) break;
        tbui_release_holds(a);
        if (tb_tty_winch) {
            tb_tty_winch = 0;
            resize(a);
        }
        if (rc > 0) {
            if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) read_input(a);
            if (fds[1].revents & POLLIN) tb_kids_reap();
            if (a->link.fd >= 0 && (fds[2].revents & (POLLIN | POLLHUP | POLLERR))) {
                (void)tb_elink_read(&a->link, a->now, on_engine_line, a); /* a loss is handled below */
            }
            if (fds[3].revents & POLLIN) tbui_inotify_readable(a);
            if (fds[4].revents & POLLIN) tbui_pw_iterate(a);
            for (int i = 5; i < n; i++)
                if (fds[i].revents) tb_kids_readable(fds[i].fd);
        }
        /* what waits for a time */
        if (a->link_was_up && a->link.fd < 0) { /* lost on a read or on a send: handled once */
            a->link_was_up = false;
            link_lost(a);
        }
        if (a->link.fd >= 0 && !a->state_seen && a->now - a->link.up_since >= LINK_HUNG) {
            /* connected, but the engine says nothing (hung): the line is dropped and tried again, slower */
            tb_elink_drop(&a->link, a->now);
            a->link_was_up = false;
            tbui_say(a, "The engine does not answer (reconnecting).", true);
            a->need_frame = true;
        }
        if (tb_elink_connect(&a->link, a->now)) {
            a->had_link = true;
            a->link_was_up = true;
            a->state_seen = false;
            if (a->pending[0]) {
                (void)tb_elink_send(&a->link, a->now, a->pending);
                a->pending[0] = '\0';
            }
            a->engine_said = false;
            a->need_frame = true;
        } else if (a->link.fd < 0 && !a->engine_said && (a->link.spawn_failed || a->link.spawns >= 2)) {
            a->engine_said = true;
            if (a->link.spawn_failed) tbui_say(a, "Cannot start the engine (is tapebox installed?)", true);
            else tbui_sayf(a, true, "The engine does not start (see %s/engine.log; is PipeWire running?)", a->run_dir);
        }
        tbui_flush_faders(a);
        tbui_scan_tick(a);
        tbui_scribe_tick(a);
        tbui_player_tick(a);
        sample_res(a);
        if (a->in.len > 0 && a->now - a->last_input >= ESC_WAIT) process_events(a, true); /* a lone Esc is Esc */
        if (a->msg[0] && a->now >= a->msg_until) {
            a->msg[0] = '\0';
            a->need_frame = true;
        }
        /* frames go on unfocused: in a tiling window manager the window is still on screen */
        double period = moving(a) ? FRAME_FAST : FRAME_SLOW;
        double since = a->now - a->last_frame;
        if ((a->need_frame && since >= FRAME_FAST - 0.001) || since >= period - 0.001) draw_frame(a);
    }
    return 0;
}

/* ---------------------------------------------------------------- start and end */

static int usage(FILE *to)
{
    fputs("usage: tapebox-ui          the recorder's window in this terminal (also: tapebox ui)\n"
          "       tapebox-ui --version | --help\n"
          "keys: ? inside the window\n",
          to);
    return to == stdout ? 0 : 2;
}

int main(int argc, char **argv)
{
    if (argc == 2 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0)) {
        puts("tapebox-ui " TAPEBOX_VERSION);
        return 0;
    }
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) return usage(stdout);
    if (argc != 1) return usage(stderr);
    /* the test hook: fd 3 is looked at before anything of ours can take it */
    int dump_fd = -1;
    const char *test = getenv("TAPEBOX_UI_TEST");
    if (test && tb_streq(test, "1") && fcntl(3, F_GETFD) >= 0) {
        dump_fd = 3;
        fcntl(3, F_SETFD, FD_CLOEXEC); /* the children must not hold it */
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("tapebox-ui: it draws in a terminal (run it in one, or use `tapebox status`)\n", stderr);
        return 1;
    }
    tb_uiapp *a = calloc(1, sizeof *a);
    if (!a) return 1;
    a->dump_fd = dump_fd;
    a->drag_strip = -1;
    a->click_path[0] = '\0';
    a->focus = TB_FOCUS_DECK;
    a->now = tbui_clock();
    tb_res_init(&a->res);
    a->clk_tck = sysconf(_SC_CLK_TCK);
    a->page_size = sysconf(_SC_PAGESIZE);
    tb_copy(a->home, sizeof a->home, tb_home());
    if (!tb_run_dir(a->run_dir, sizeof a->run_dir, true)) {
        fputs("tapebox-ui: cannot make the run directory\n", stderr);
        free(a);
        return 1;
    }
    tb_conn_program(a->prog, sizeof a->prog);
    int sfd = tb_kids_init();
    if (sfd < 0 || !tbui_recs_start(a)) {
        fputs("tapebox-ui: cannot start (out of memory?)\n", stderr);
        free(a);
        return 1;
    }
    tb_elink_init(&a->link, a->run_dir);
    int w = 80, h = 24;
    if (!tb_tty_open(&w, &h)) {
        tbui_recs_stop(a);
        fputs("tapebox-ui: cannot use this terminal\n", stderr);
        free(a);
        return 1;
    }
    if (!tb_term_init(&a->term, w, h)) {
        tb_tty_close();
        tbui_recs_stop(a);
        fputs("tapebox-ui: this terminal's size is not usable\n", stderr);
        free(a);
        return 1;
    }
    a->w = w;
    a->h = h;
    if (a->dump_fd >= 0) {
        a->dump_cap = (size_t)w * (size_t)h * 4 + (size_t)h + 8;
        a->dump = malloc(a->dump_cap);
    }
    /* the signals that end or resize us are held back, and let in by ppoll only (see run_loop); SIGCHLD stays
     * blocked all the time: the signalfd reads it */
    sigset_t block, wait_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGHUP);
    sigaddset(&block, SIGWINCH);
    sigprocmask(SIG_BLOCK, &block, &wait_mask);
    signal(SIGPIPE, SIG_IGN); /* a test's reader of the screen may go away: that is an error to write(), not the end */
    run_loop(a, sfd, &wait_mask);
    tb_tty_close(); /* first: the terminal is usable again while the rest is cleaned up */
    tbui_recs_stop(a);
    tb_elink_close(&a->link);
    tb_term_free(&a->term);
    free(a->dump);
    free(a);
    return 0;
}
