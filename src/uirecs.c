/* The recordings side of tapebox-ui: the folder's list and its watch, the lengths and waveforms asked of
 * `tapebox info` / `tapebox peaks`, the player, the transcript, and every child process that works on a
 * recording (transcribe, convert, trash, open, copy). */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "jread.h"
#include "paths.h"
#include "share.h"
#include "uiapp.h"

#define SCAN_EVERY 0.25 /* the list is read again at most four times a second */

/* ---------------------------------------------------------------- small helpers */

static uint64_t fnv(const char *s)
{
    uint64_t h = 1469598103934665603ULL;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return h;
}

static const char *base_of(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static bool exists(const char *path)
{
    struct stat sb;
    return lstat(path, &sb) == 0;
}

/* a file the engine is writing right now (the recording or one of its channel files): never read. Its
 * header is not written yet, or not whole, so what reads it fails ("Format not recognised"), and its size
 * changes all the time, so a failure would not even be remembered. */
static bool being_written(const tb_uiapp *a, const char *path)
{
    return a->st.state != TB_IDLE && tb_recs_is_writing(path, a->st.file);
}

/* made in the last seconds: maybe a recording whose start the engine has not told us yet (the folder's watch
 * can be quicker than the engine's word) */
static bool just_made(const char *path)
{
    struct stat sb;
    struct timespec now;
    if (stat(path, &sb) != 0 || clock_gettime(CLOCK_REALTIME, &now) != 0) return false;
    double age = (double)(now.tv_sec - sb.st_mtim.tv_sec) + (double)(now.tv_nsec - sb.st_mtim.tv_nsec) / 1e9;
    return age >= 0.0 && age < 3.0; /* (a date in the future is not young: its error must show) */
}

/* the row the list's cursor is on, whatever the box shows */
static const tb_rec *sel_rec(const tb_uiapp *a)
{
    return a->view.sel >= 0 && a->view.sel < a->recs.n ? &a->recs.items[a->view.sel] : NULL;
}

bool tbui_live_row(const tb_uiapp *a)
{
    return a->st.state != TB_IDLE && a->st.file[0];
}

/* the recording being made is selected from the start of the recording, until the user picks another one */
bool tbui_live_selected(const tb_uiapp *a)
{
    return tbui_live_row(a) && (!sel_rec(a) || !tb_streq(a->picked_during, a->st.file));
}

/* the recording an action works on: never the one under the cursor while the live row is the selected one (the
 * old row is not marked then: a delete or a transcription of it would come from nowhere) */
const tb_rec *tbui_current(const tb_uiapp *a)
{
    return tbui_live_selected(a) ? NULL : sel_rec(a);
}

/* "name.flac" -> "name" */
static void stem_of(const char *path, char *out, size_t n)
{
    tb_copy(out, n, base_of(path));
    char *dot = strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
}

/* the text after the tapebox program's own prefix: the reason a child gave */
static const char *reason(const char *line)
{
    return strncmp(line, "tapebox: ", 9) == 0 ? line + 9 : line;
}

/* ---------------------------------------------------------------- lengths and waveforms (caches) */

#define SEC_UNKNOWN (-1.0) /* not asked yet */
#define SEC_BAD (-2.0)     /* asked, and nothing usable came back: shown as unknown, not asked again */

/* a recording that was cut short (the engine killed) can carry a header that does not know its length, and
 * libsndfile then says billions of seconds */
static double sane_seconds(double s)
{
    return isfinite(s) && s > 0.0 && s < 360000.0 ? s : SEC_BAD;
}

static double len_get(const tb_uiapp *a, const tb_rec *r)
{
    uint64_t h = fnv(r->path);
    for (int i = 0; i < TB_LEN_CACHE; i++)
        if (a->lens[i].h == h && a->lens[i].mtime == r->mtime && a->lens[i].size == r->size) return a->lens[i].seconds;
    return SEC_UNKNOWN;
}

static void len_put(tb_uiapp *a, const char *path, double mtime, long long size, double seconds)
{
    uint64_t h = fnv(path);
    int slot = -1;
    for (int i = 0; i < TB_LEN_CACHE && slot < 0; i++)
        if (a->lens[i].h == h) slot = i;
    if (slot < 0) {
        slot = a->len_next;
        a->len_next = (a->len_next + 1) % TB_LEN_CACHE;
    }
    a->lens[slot] = (tb_len_entry){h, mtime, size, seconds};
    a->info_progress++;
}

static void apply_lengths(tb_uiapp *a)
{
    for (int i = 0; i < a->recs.n; i++) a->recs.items[i].seconds = len_get(a, &a->recs.items[i]);
}

/* ---------------------------------------------------------------- children */

static void kid_start_failed(tb_uiapp *a, const char *what)
{
    tbui_sayf(a, true, "Cannot run %s: %s", what, strerror(errno));
}

static void parse_info(tb_uiapp *a, const char *line)
{
    tb_jr j;
    char key[24], path[TB_PATH] = "";
    bool ok = false;
    double secs = 0.0;
    tb_jr_open(&j, line, strlen(line));
    if (!tb_jr_enter(&j, '{')) return;
    while (tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "file")) (void)tb_jr_copy(&j, path, sizeof path);
        else if (tb_streq(key, "ok")) (void)tb_jr_bool(&j, &ok);
        else if (tb_streq(key, "seconds")) (void)tb_jr_number(&j, &secs);
        else (void)tb_jr_skip(&j);
    }
    if (j.bad || !path[0]) return;
    for (int i = 0; i < a->recs.n; i++) {
        tb_rec *r = &a->recs.items[i];
        if (!tb_streq(r->path, path)) continue;
        r->seconds = ok ? sane_seconds(secs) : SEC_BAD;
        len_put(a, r->path, r->mtime, r->size, r->seconds);
        a->need_frame = true;
        return;
    }
}

static void parse_peaks(tb_uiapp *a, const char *line)
{
    tb_jr j;
    char key[24];
    double secs = 0.0;
    int slot = a->peak_next, n = 0;
    tb_peak_entry *e = &a->peaks[slot];
    if (a->peak_cur == slot) a->peak_cur = -1;
    e->n = 0;
    e->h = 0;
    tb_jr_open(&j, line, strlen(line));
    if (!tb_jr_enter(&j, '{')) return;
    while (tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "seconds")) {
            (void)tb_jr_number(&j, &secs);
        } else if (tb_streq(key, "peaks")) {
            if (!tb_jr_enter(&j, '[')) break;
            while (tb_jr_item(&j)) {
                double v;
                if (!tb_jr_number(&j, &v)) break;
                if (n < TB_PEAK_BINS) e->v[n++] = !(v > 0.0) ? 0.0f : v > 1.0 ? 1.0f : (float)v;
            }
        } else {
            (void)tb_jr_skip(&j);
        }
    }
    if (j.bad || n == 0) return;
    e->h = a->peak_req_h;
    e->mtime = a->peak_req_mtime;
    e->size = a->peak_req_size;
    e->n = n;
    a->peak_cur = slot;
    a->peak_next = (slot + 1) % TB_PEAK_CACHE;
    const tb_rec *r = sel_rec(a);
    if (sane_seconds(secs) > 0.0 && r && fnv(r->path) == e->h) {
        tb_rec *w = &a->recs.items[a->view.sel];
        w->seconds = secs;
        len_put(a, w->path, w->mtime, w->size, secs);
    }
    a->need_frame = true;
}

/* what `tapebox share --json` said: the files made, what was skipped and why, the notes, or the error. It becomes
 * the message line (share_said) and the paths the shared popup acts on. */
static void parse_share(tb_uiapp *a, const char *line)
{
    tb_jr j;
    char key[24], made[480] = "", skips[400] = "", notes[400] = "", error[320] = "";
    size_t mlen = 0, slen = 0, nlen = 0;
    bool no_transcript = false;
    a->share_page[0] = a->share_path[0] = '\0';
    tb_jr_open(&j, line, strlen(line));
    if (!tb_jr_enter(&j, '{')) return;
    while (tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "error")) {
            (void)tb_jr_copy(&j, error, sizeof error);
        } else if (tb_streq(key, "made") && tb_jr_enter(&j, '[')) {
            while (tb_jr_item(&j) && tb_jr_enter(&j, '{')) {
                char k2[16], kind[16] = "", path[TB_PATH] = "";
                while (tb_jr_key(&j, k2, sizeof k2)) {
                    if (tb_streq(k2, "kind")) (void)tb_jr_copy(&j, kind, sizeof kind);
                    else if (tb_streq(k2, "path")) (void)tb_jr_copy(&j, path, sizeof path);
                    else (void)tb_jr_skip(&j);
                }
                if (!path[0]) continue;
                if (mlen + 1 < sizeof made) mlen += (size_t)snprintf(made + mlen, sizeof made - mlen, "%s%s", mlen ? ", " : "", base_of(path));
                if (mlen >= sizeof made) mlen = sizeof made - 1;
                if (tb_streq(kind, "html")) {
                    tb_copy(a->share_page, sizeof a->share_page, path);
                    tb_copy(a->share_path, sizeof a->share_path, path);
                } else if (!a->share_path[0]) {
                    tb_copy(a->share_path, sizeof a->share_path, path);
                }
            }
        } else if (tb_streq(key, "skipped") && tb_jr_enter(&j, '[')) {
            while (tb_jr_item(&j) && tb_jr_enter(&j, '{')) {
                char k2[16], kind[16] = "", why[256] = "";
                while (tb_jr_key(&j, k2, sizeof k2)) {
                    if (tb_streq(k2, "kind")) (void)tb_jr_copy(&j, kind, sizeof kind);
                    else if (tb_streq(k2, "why")) (void)tb_jr_copy(&j, why, sizeof why);
                    else (void)tb_jr_skip(&j);
                }
                if (strncmp(why, "no transcript", 13) == 0) { /* said once, in the UI's own words, below */
                    no_transcript = true;
                } else if (slen + 1 < sizeof skips) {
                    slen += (size_t)snprintf(skips + slen, sizeof skips - slen, "%sSkipped %s: %s", slen ? ". " : "", kind, why);
                    if (slen >= sizeof skips) slen = sizeof skips - 1;
                }
            }
        } else if (tb_streq(key, "notes") && tb_jr_enter(&j, '[')) {
            while (tb_jr_item(&j)) {
                char one[320];
                if (!tb_jr_copy(&j, one, sizeof one)) break;
                if (strncmp(one, "no transcript", 13) == 0) {
                    no_transcript = true;
                } else if (nlen + 1 < sizeof notes) { /* all of them: the over-10 MB warning must show */
                    nlen += (size_t)snprintf(notes + nlen, sizeof notes - nlen, "%s%s", nlen ? ". " : "", one);
                    if (nlen >= sizeof notes) nlen = sizeof notes - 1;
                }
            }
        } else {
            (void)tb_jr_skip(&j);
        }
    }
    if (j.bad) return;
    if (error[0]) {
        snprintf(a->share_said, sizeof a->share_said, "Cannot share: %s", error);
        return;
    }
    /* a recording nobody transcribed is not an error: it says so, and how to fix it (the key here is t) */
    a->share_warn = skips[0] != '\0';
    size_t w = (size_t)snprintf(a->share_said, sizeof a->share_said, "%s%s", made[0] ? "Made " : "Nothing made", made);
    const char *parts[] = {skips, notes, no_transcript ? "This recording has no transcript yet: press t to write it down." : ""};
    for (size_t i = 0; i < TB_LEN(parts); i++) {
        if (!parts[i][0] || w >= sizeof a->share_said) continue;
        w += (size_t)snprintf(a->share_said + w, sizeof a->share_said - w, ". %s", parts[i]);
    }
}

static void on_kid_line(void *ctx, int id, const char *line)
{
    tb_uiapp *a = ctx;
    if (!line[0]) return;
    if (id <= 0 || id >= KID_COUNT) return;
    if (id == KID_INFO) {
        parse_info(a, line);
    } else if (id == KID_PEAKS) {
        if (line[0] == '{') parse_peaks(a, line);
        else tb_copy(a->kid_last[id], sizeof a->kid_last[id], reason(line));
    } else if (id == KID_SCRIBE && line[0] == '{') {
        char ev[16] = "", msg[200] = "";
        double pct;
        if (tb_json_str(line, "ev", ev, sizeof ev)) {
            if (tb_streq(ev, "error") && tb_json_str(line, "msg", msg, sizeof msg)) tb_copy(a->kid_last[id], sizeof a->kid_last[id], msg);
            else if (tb_streq(ev, "progress") && tb_json_num(line, "percent", &pct)) a->scribe_pct = pct < 0 ? 0 : pct > 100 ? 100 : (int)pct;
            a->need_frame = true;
        }
    } else if (id == KID_SHARE && line[0] == '{') {
        parse_share(a, line);
    } else if (line[0] != '{') {
        tb_copy(a->kid_last[id], sizeof a->kid_last[id], reason(line));
    }
}

static void ask_lengths(tb_uiapp *a);
static void scan_now(tb_uiapp *a);
static void watch_folder(tb_uiapp *a);
static void trash_stage_two(tb_uiapp *a);

/* the clipboard through the terminal (OSC 52): `what` is named in the message */
static void osc52_send(tb_uiapp *a, const char *data, size_t len, bool cut, const char *what)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *raw = (const unsigned char *)data;
    char *out = malloc(len / 3 * 4 + 16);
    if (!out) return;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned)raw[i] << 16 | (i + 1 < len ? (unsigned)raw[i + 1] << 8 : 0u) | (i + 2 < len ? raw[i + 2] : 0u);
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < len ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < len ? B64[v & 63] : '=';
    }
    out[o] = '\0';
    static const char HEAD[] = "\x1b]52;c;";
    static const char TAIL[] = "\x07";
    bool ok = tbui_write_all(STDOUT_FILENO, HEAD, sizeof HEAD - 1) && tbui_write_all(STDOUT_FILENO, out, o) &&
              tbui_write_all(STDOUT_FILENO, TAIL, sizeof TAIL - 1);
    free(out);
    if (!ok) tbui_say(a, "Cannot reach the clipboard", true);
    else if (cut) tbui_sayf(a, true, "Only the first 60 KB of %s went to the clipboard (through the terminal).", what);
    else if (strcmp(what, "path") == 0) tbui_say(a, "Path sent to the clipboard (through the terminal; some terminals ignore it).", false);
    else tbui_sayf(a, false, "%c%s is on the clipboard (through the terminal).", what[0] >= 'a' && what[0] <= 'z' ? what[0] - 32 : what[0], what + 1);
}

static void osc52_copy(tb_uiapp *a, const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) {
        tbui_say(a, "Cannot read the transcript", true);
        return;
    }
    unsigned char raw[60000];
    size_t len = fread(raw, 1, sizeof raw, f);
    bool cut = fgetc(f) != EOF; /* more than the terminals take: the start goes */
    fclose(f);
    osc52_send(a, (const char *)raw, len, cut, "the transcript");
}

static void on_kid_done(void *ctx, int id, int status);

static void clip_done(tb_uiapp *a)
{
    if (a->clip_tmp[0]) unlink(a->clip_tmp);
    a->clip_tmp[0] = '\0';
}

/* the clipboard: wl-copy, then xclip, whichever is installed and works, and only then OSC 52 (which many
 * terminals ignore). The text comes from the file a->clip_path (the transcript, or a temp file with a path). */
static void clip_try(tb_uiapp *a)
{
    static const char *const tools[][4] = {{"wl-copy", NULL, NULL, NULL}, {"xclip", "-selection", "clipboard", NULL}};
    while (a->clip_stage < (int)TB_LEN(tools)) {
        a->kid_last[KID_CLIP][0] = '\0';
        if (tb_kid_start_in(tools[a->clip_stage], KID_CLIP, a->clip_path, on_kid_line, on_kid_done, a) >= 0) return;
        a->clip_stage++;
    }
    if (a->clip_is_path) {
        char path[TB_PATH];
        tb_copy(path, sizeof path, a->share_path);
        clip_done(a);
        osc52_send(a, path, strlen(path), false, "path");
    } else {
        osc52_copy(a, a->clip_path);
    }
}

static void on_kid_done(void *ctx, int id, int status)
{
    tb_uiapp *a = ctx;
    if (id >= KID_OPEN_BASE) { /* an xdg-open: nothing to say unless it did not work */
        if (status != 0) tbui_say(a, "Cannot open it (xdg-open failed).", true);
        return;
    }
    if (id <= 0 || id >= KID_COUNT) return;
    const char *why = a->kid_last[id][0] ? a->kid_last[id] : "";
    switch (id) {
    case KID_INFO:
        /* the next batch, unless this one told nothing (then the next rescan tries again) */
        if (a->info_progress > 0) ask_lengths(a);
        break;
    case KID_PEAKS:
        /* a file still being written is not broken: nothing said, nothing remembered (it is not asked again
         * while it is recorded, and once it is finished it reads well) */
        if (status != 0 && being_written(a, a->peak_req_path)) break;
        if (status != 0 && just_made(a->peak_req_path)) {
            a->peak_retry_at = a->now + 3.5; /* asked again once it is older: a broken file then says so */
            break;
        }
        if (status != 0 && a->peak_cur < 0) tbui_sayf(a, true, "This file cannot be read%s%s", why[0] ? ": " : "", why);
        if (status > 0 && status < 128 && a->peak_cur < 0) { /* it ended by itself and made nothing (not: was replaced) */
            a->bad[a->bad_next] = (tb_peak_bad){a->peak_req_h, a->peak_req_mtime, a->peak_req_size};
            a->bad_next = (a->bad_next + 1) % TB_PEAK_BAD;
        }
        break;
    case KID_SCRIBE: {
        char name[256];
        stem_of(a->scribe_for, name, sizeof name);
        if (status == 0) tbui_sayf(a, false, "Written down: %s", name);
        else if (status == 128 + SIGTERM || status == 130) tbui_say(a, "Stopped writing down.", false);
        else tbui_sayf(a, true, "Cannot write it down: %s", why[0] ? why : "the transcriber stopped");
        a->scribe_pct = -1;
        a->scribe_at = 0.0;
        tbui_scan_soon(a);
        break;
    }
    case KID_CONVERT:
        a->copying = false;
        if (status == 0) tbui_sayf(a, false, "Saved a copy: %s", base_of(a->convert_to));
        else tbui_sayf(a, true, "Cannot save the copy: %s", why[0] ? why : "the conversion failed");
        scan_now(a);
        break;
    case KID_TRASH:
        if (status != 0) {
            tbui_sayf(a, true, "Cannot move %s to the trash: %s", a->trash_name, why[0] ? why : "gio failed");
            a->trash_stage = 0;
            scan_now(a);
        } else if (a->trash_stage == 1 && a->trash_extra[0][0]) {
            a->trash_stage = 2;
            trash_stage_two(a);
        } else {
            if (a->trash_stage != 0) tbui_sayf(a, false, "Moved to the trash: %s", a->trash_name);
            a->trash_stage = 0;
            scan_now(a);
        }
        break;
    case KID_NAME:
        if (status == 0) tbui_say(a, a->speaker_msg[0] ? a->speaker_msg : "Renamed", false);
        else tbui_sayf(a, true, "Cannot rename: %s", why[0] ? why : "the transcriber failed");
        scan_now(a);
        break;
    case KID_SHARE:
        a->share_t0 = 0;
        if (a->share_stopping) {
            a->share_stopping = false;
            tbui_say(a, "Stopped making share files.", false);
        } else if (status == 0 || status == 2) {
            char dir[TB_PATH];
            tb_copy(dir, sizeof dir, a->share_path);
            char *slash = strrchr(dir, '/');
            if (slash) *slash = '\0';
            size_t hl = strlen(a->home);
            bool under = hl > 1 && strncmp(dir, a->home, hl) == 0 && (dir[hl] == '/' || dir[hl] == '\0');
            if (a->share_path[0] && slash)
                tbui_sayf(a, status == 2 && a->share_warn, "%s. In %s%s", a->share_said[0] ? a->share_said : "Made the share files",
                          under ? "~" : "", under ? dir + hl : dir);
            else
                tbui_say(a, a->share_said[0] ? a->share_said : "Made the share files.", status == 2 && a->share_warn);
            a->msg_until = a->now + 60.0; /* where the files are: long enough to read and find */
            /* the next step, unless the user is in the middle of something else */
            if (a->share_path[0] && a->popup == TB_POP_NONE && a->edit == TB_E_NONE) {
                a->popup = TB_POP_SHARED;
                a->popup_sel = 0;
                a->popup_ignore_until = tbui_clock() + 0.3; /* an Enter typed just before must not pick an entry */
            }
        } else {
            tbui_sayf(a, true, "%s", a->share_said[0] ? a->share_said : why[0] ? why : "Cannot make the share files.");
        }
        scan_now(a);
        break;
    case KID_CLIP:
        if (status == 0) {
            tbui_say(a, a->clip_is_path ? "Path sent to the clipboard." : "The transcript is on the clipboard.", false);
            clip_done(a);
        } else {
            a->clip_stage++; /* the next tool, and last the terminal's own way */
            clip_try(a);
        }
        break;
    default:
        break;
    }
    a->kid_last[id][0] = '\0';
    a->need_frame = true;
}

/* argv for a child: the tapebox program and its words */
static int run(tb_uiapp *a, int id, const char *const *argv)
{
    a->kid_last[id][0] = '\0';
    int fd = tb_kid_start(argv, id, on_kid_line, on_kid_done, a);
    if (fd < 0) kid_start_failed(a, argv[0]);
    return fd;
}

static void detached(tb_uiapp *a, const char *what, const char *path)
{
    static int serial;
    const char *const argv[] = {what, path, NULL};
    serial = (serial + 1) % 100000;
    if (tb_kid_start_detached(argv, KID_OPEN_BASE + serial, on_kid_done, a) < 0) kid_start_failed(a, what);
}

/* ---------------------------------------------------------------- the list */

static void ask_lengths(tb_uiapp *a)
{
    if (tb_kid_running(KID_INFO)) return;
    const char *argv[TB_INFO_BATCH + 3];
    int n = 0;
    argv[n++] = a->prog;
    argv[n++] = "info";
    for (int i = 0; i < a->recs.n && n < TB_INFO_BATCH + 2; i++)
        if (a->recs.items[i].seconds == SEC_UNKNOWN && !being_written(a, a->recs.items[i].path)) argv[n++] = a->recs.items[i].path;
    if (n == 2) return;
    argv[n] = NULL;
    a->info_progress = 0;
    if (tb_kid_start(argv, KID_INFO, on_kid_line, on_kid_done, a) < 0) kid_start_failed(a, a->prog);
}

static void free_space(tb_uiapp *a)
{
    a->free_at = a->now + 5.0;
    a->free_bytes = -1;
    char path[TB_PATH];
    if (!tb_copy(path, sizeof path, a->st.folder) || !path[0]) return;
    for (int tries = 0; tries < 8; tries++) { /* a folder that is not made yet: the room is the nearest one's */
        struct statvfs sv;
        if (statvfs(path, &sv) == 0) {
            double bytes = (double)sv.f_bavail * (double)sv.f_frsize;
            a->free_bytes = bytes < 9.0e18 ? (long long)bytes : -1;
            return;
        }
        char *slash = strrchr(path, '/');
        if (!slash || slash == path) return;
        *slash = '\0';
    }
}

/* where the listened channel's file is: the recording, or one of its channel files */
static const char *listen_file(const tb_rec *r, int idx)
{
    if (idx <= 0) return r->path;
    int k = 0;
    for (int i = 0; i < 3; i++) {
        if (!r->stem_path[i][0]) continue;
        if (++k == idx) return r->stem_path[i];
    }
    return r->path;
}

static int listen_count(const tb_rec *r)
{
    int k = 1;
    for (int i = 0; i < 3; i++)
        if (r->stem_path[i][0]) k++;
    return k;
}

const char *tbui_listen_name(const tb_uiapp *a)
{
    const tb_rec *r = tbui_current(a);
    if (!r || a->listen <= 0) return "mix";
    const char *p = listen_file(r, a->listen);
    if (strstr(p, "(Microphone)")) return "mic";
    if (strstr(p, "(Call)")) return "call";
    if (strstr(p, "(Other")) return "other";
    return "track";
}

static void want_peaks(tb_uiapp *a)
{
    const char *path = a->listen_path;
    struct stat sb;
    if (!path[0] || being_written(a, path) || stat(path, &sb) != 0) {
        tb_kid_kill(KID_PEAKS);
        a->peak_cur = -1;
        return;
    }
    uint64_t h = fnv(path);
    double mtime = (double)sb.st_mtim.tv_sec + (double)sb.st_mtim.tv_nsec / 1e9;
    long long size = (long long)sb.st_size;
    for (int i = 0; i < TB_PEAK_CACHE; i++)
        if (a->peaks[i].n > 0 && a->peaks[i].h == h && a->peaks[i].mtime == mtime && a->peaks[i].size == size) {
            a->peak_cur = i;
            return;
        }
    a->peak_cur = -1;
    for (int i = 0; i < TB_PEAK_BAD; i++)
        if (a->bad[i].h == h && a->bad[i].mtime == mtime && a->bad[i].size == size) return; /* it failed before: it is the same file */
    if (tb_kid_running(KID_PEAKS) && a->peak_req_h == h && a->peak_req_mtime == mtime && a->peak_req_size == size) return;
    a->peak_req_h = h;
    a->peak_req_mtime = mtime;
    a->peak_req_size = size;
    tb_copy(a->peak_req_path, sizeof a->peak_req_path, path);
    char bins[16];
    snprintf(bins, sizeof bins, "%d", TB_PEAK_BINS);
    const char *const argv[] = {a->prog, "peaks", path, bins, NULL};
    run(a, KID_PEAKS, argv); /* a question about another file is replaced: the picture of a file nobody looks at */
}

/* what the transcript box shows: the final transcript of the selected recording, or, while a recording is made or
 * written down and has none yet, the live one the follower keeps (what it said so far, dim, to be replaced). The
 * recording being made is not in the list (recs.c): it counts as selected until the user picks a recording during it
 * (that one's own transcript shows, and copy, open and rename work on it as ever), and again after Up at the top. */
static void load_transcript(tb_uiapp *a)
{
    const tb_rec *r = sel_rec(a);
    bool making = tbui_live_selected(a);
    const char *subject = making ? a->st.file : r ? r->path : "";
    const char *path = r && r->transcript[0] && tb_streq(r->path, subject) ? r->transcript : "";
    bool live = false;
    tb_live_files lf;
    if (!path[0] && subject[0] && tb_live_files_for(subject, &lf)) {
        bool followed = a->scribe_seen && tb_streq(a->scribe_rec, subject);
        if ((making || followed) && access(lf.json, F_OK) == 0) {
            path = lf.json;
            live = true;
        } else if (making && followed && a->scribe_live) {
            live = true; /* a transcriber follows it and has written nothing down yet: listening, not "no transcript" */
        }
    }
    double mtime = 0.0;
    long long size = -1;
    struct stat sb;
    if (path[0] && stat(path, &sb) == 0) {
        mtime = (double)sb.st_mtim.tv_sec + (double)sb.st_mtim.tv_nsec / 1e9;
        size = (long long)sb.st_size;
    }
    a->tr_live = live;
    if (tb_streq(path, a->tr_path) && mtime == a->tr_mtime && size == a->tr_size) return;
    if (a->have_tr) tb_transcript_free(&a->tr);
    a->have_tr = false;
    tb_copy(a->tr_path, sizeof a->tr_path, path);
    a->tr_mtime = mtime;
    a->tr_size = size;
    if (!path[0]) return;
    char err[160];
    if (tb_transcript_read_json(&a->tr, path, err, sizeof err)) {
        a->have_tr = true;
    } else {
        tb_transcript_free(&a->tr);
        if (!live) tbui_say(a, "This transcript cannot be read.", true); /* a live file caught half written is read again at its next write */
    }
}

static void select_idx(tb_uiapp *a, int idx)
{
    if (a->recs.n <= 0) {
        a->view.sel = 0;
        a->sel_path[0] = '\0';
        a->listen_path[0] = '\0';
        a->listen = 0;
        tbui_play_stop(a);
        a->loaded[0] = '\0';
        want_peaks(a);
        load_transcript(a);
        return;
    }
    if (idx < 0) idx = 0;
    if (idx >= a->recs.n) idx = a->recs.n - 1;
    const tb_rec *r = &a->recs.items[idx];
    bool changed = !tb_streq(r->path, a->sel_path);
    a->view.sel = idx;
    if (changed) {
        tb_copy(a->sel_path, sizeof a->sel_path, r->path);
        a->listen = 0;
        a->tr_sel = -1;
        a->view.tr_scroll = 0;
    }
    if (a->listen >= listen_count(r)) a->listen = 0;
    tb_copy(a->listen_path, sizeof a->listen_path, listen_file(r, a->listen));
    if (a->loaded[0] && !tb_streq(a->loaded, a->listen_path)) {
        tbui_play_stop(a);
        a->loaded[0] = '\0';
    }
    want_peaks(a);
    load_transcript(a);
}

void tbui_select(tb_uiapp *a, int idx)
{
    a->select_next[0] = '\0'; /* the user chose: the recording that was to be shown no longer matters */
    /* during a recording: the one chosen, not the live transcript of the one being made */
    tb_copy(a->picked_during, sizeof a->picked_during, a->st.state != TB_IDLE ? a->st.file : "");
    select_idx(a, idx);
    a->need_frame = true;
}

void tbui_select_live(tb_uiapp *a)
{
    a->picked_during[0] = '\0';
    load_transcript(a);
    a->need_frame = true;
}

static void scan_now(tb_uiapp *a)
{
    a->scan_dirty = false;
    a->scan_at = a->now + SCAN_EVERY;
    const char *writing = a->st.state != TB_IDLE ? a->st.file : "";
    int n = a->st.folder[0] ? tb_recs_scan(&a->recs, a->st.folder, writing) : -1;
    if (n < 0) a->recs.n = 0;
    apply_lengths(a);
    int idx = -1;
    for (int pass = 0; pass < 2 && idx < 0; pass++) {
        /* the recording that just ended is shown once no field or popup is open: it must not move under them */
        const char *want = pass == 0 ? (a->edit != TB_E_NONE || a->popup != TB_POP_NONE ? "" : a->select_next) : a->sel_path;
        if (!want[0]) continue;
        for (int i = 0; i < a->recs.n && idx < 0; i++)
            if (tb_streq(a->recs.items[i].path, want)) idx = i;
        if (idx >= 0 && pass == 0) a->select_next[0] = '\0';
    }
    if (idx < 0) idx = a->view.sel; /* the selected one is gone: the one that took its place */
    select_idx(a, idx);
    ask_lengths(a);
    free_space(a);
    a->need_frame = true;
}

void tbui_scan_soon(tb_uiapp *a)
{
    a->scan_dirty = true;
}

void tbui_scan_tick(tb_uiapp *a)
{
    if (a->watch_wd < 0 && a->now >= a->watch_try) {
        watch_folder(a);
        if (a->watch_wd >= 0) tbui_scan_soon(a); /* it came back: what changed meanwhile */
    }
    if (a->scan_dirty && a->now >= a->scan_at) scan_now(a);
    if (a->now >= a->free_at) {
        free_space(a);
        a->need_frame = true;
    }
}

double tbui_recs_deadline(const tb_uiapp *a)
{
    double t = a->free_at;
    if (a->watch_wd < 0 && a->st.folder[0] && a->watch_try < t) t = a->watch_try;
    if (a->scan_dirty && a->scan_at < t) t = a->scan_at;
    if (a->scribe_at < t) t = a->scribe_at;
    return t;
}

/* the watch on the folder: made when the folder is there, made again when it was not, or went away and came back */
static void watch_folder(tb_uiapp *a)
{
    if (a->watch_wd >= 0 || a->inotify < 0 || !a->st.folder[0]) return;
    /* no IN_MODIFY: the file being written changes all the time and is not news */
    a->watch_wd = inotify_add_watch(a->inotify, a->st.folder,
                                    IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_DELETE_SELF | IN_MOVE_SELF);
    a->watch_try = a->now + 2.0;
}

void tbui_folder_changed(tb_uiapp *a)
{
    if (tb_streq(a->watched, a->st.folder)) return;
    if (a->watch_wd >= 0) inotify_rm_watch(a->inotify, a->watch_wd);
    a->watch_wd = -1;
    tb_copy(a->watched, sizeof a->watched, a->st.folder);
    watch_folder(a);
    tbui_scan_soon(a);
    a->scan_at = a->now;
}

void tbui_inotify_readable(tb_uiapp *a)
{
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n;
    bool any = false;
    while ((n = read(a->inotify, buf, sizeof buf)) > 0) {
        any = true;
        for (char *p = buf; p < buf + n;) {
            const struct inotify_event *ev = (const struct inotify_event *)(const void *)p;
            if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) { /* the folder went away: the watch is dead */
                if (!(ev->mask & IN_IGNORED)) inotify_rm_watch(a->inotify, ev->wd);
                a->watch_wd = -1;
                a->watch_try = a->now + 0.5;
            }
            p += sizeof *ev + ev->len;
        }
    }
    if (any) tbui_scan_soon(a);
}

/* ---------------------------------------------------------------- start and stop */

bool tbui_recs_start(tb_uiapp *a)
{
    if (!tb_recs_init(&a->recs)) return false;
    a->peak_cur = -1;
    a->tr_sel = -1;
    a->scribe_pct = -1;
    a->live_behind = -1;
    a->free_bytes = -1;
    a->watch_wd = -1;
    a->free_at = 0.0;
    a->inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    pw_init(NULL, NULL);
    a->loop = pw_loop_new(NULL);
    if (a->loop) {
        pw_loop_enter(a->loop);
        char err[160];
        a->play = tb_play_new(a->loop, err, sizeof err);
    }
    return true;
}

void tbui_recs_stop(tb_uiapp *a)
{
    tb_kids_shutdown();
    if (a->play) tb_play_free(a->play); /* before the loop it lives on */
    a->play = NULL;
    if (a->loop) {
        pw_loop_leave(a->loop);
        pw_loop_destroy(a->loop);
        a->loop = NULL;
        pw_deinit();
    }
    if (a->have_tr) tb_transcript_free(&a->tr);
    a->have_tr = false;
    if (a->inotify >= 0) close(a->inotify);
    a->inotify = -1;
    tb_recs_free(&a->recs);
}

int tbui_pw_fd(const tb_uiapp *a)
{
    return a->loop ? pw_loop_get_fd(a->loop) : -1;
}

void tbui_pw_iterate(tb_uiapp *a)
{
    if (a->loop) pw_loop_iterate(a->loop, 0);
}

/* ---------------------------------------------------------------- playing */

void tbui_player_tick(tb_uiapp *a)
{
    char err[160];
    while (a->play && tb_play_error(a->play, err, sizeof err)) tbui_say(a, err[0] ? err : "Playback failed", true);
}

static bool ensure_loaded(tb_uiapp *a)
{
    if (!a->play) {
        tbui_say(a, "Playback is not available (no sound system)", true);
        return false;
    }
    if (!a->listen_path[0]) return false;
    if (tb_streq(a->loaded, a->listen_path)) return true;
    char err[200];
    if (!tb_play_load(a->play, a->listen_path, err, sizeof err)) {
        a->loaded[0] = '\0';
        tbui_sayf(a, true, "Cannot play it: %s", err);
        return false;
    }
    tb_copy(a->loaded, sizeof a->loaded, a->listen_path);
    return true;
}

void tbui_play_toggle(tb_uiapp *a)
{
    if (!tbui_current(a) || !ensure_loaded(a)) return;
    tb_play_toggle(a->play);
    a->need_frame = true;
}

void tbui_play_stop(tb_uiapp *a)
{
    if (a->play && a->loaded[0]) tb_play_stop(a->play);
}

void tbui_seek_by(tb_uiapp *a, double seconds)
{
    if (!a->play || !tb_streq(a->loaded, a->listen_path) || tb_play_state(a->play) == TB_PLAY_STOPPED) return;
    tb_play_seek(a->play, tb_play_pos(a->play) + seconds);
    a->need_frame = true;
}

/* to a place in the file, and play from there (a click in the waveform) */
static void play_from(tb_uiapp *a, double seconds)
{
    if (!tbui_current(a) || !ensure_loaded(a)) return;
    tb_play_seek(a->play, seconds);
    if (tb_play_state(a->play) != TB_PLAY_PLAYING) tb_play_toggle(a->play);
    a->need_frame = true;
}

/* the player's length when it is believable (a cut-short file can claim billions of seconds), else 0: the view then
 * falls back to the list's length, which shows "--:--" for an unknown one */
double tbui_play_len(const tb_uiapp *a)
{
    double len = a->play ? tb_play_len(a->play) : 0.0;
    return sane_seconds(len) > 0.0 ? len : 0.0;
}

void tbui_seek_fraction(tb_uiapp *a, double fraction)
{
    const tb_rec *r = tbui_current(a);
    if (!r || !ensure_loaded(a)) return;
    double len = tbui_play_len(a);
    if (!(len > 0.0)) len = r->seconds;
    if (!(len > 0.0)) return;
    play_from(a, (fraction < 0.0 ? 0.0 : fraction > 1.0 ? 1.0 : fraction) * len);
}

bool tbui_live_wait(tb_uiapp *a)
{
    if (!a->tr_live) return false;
    tbui_say(a, "The transcript is still being written: wait for it to finish.", false);
    return true;
}

void tbui_play_line(tb_uiapp *a, int line)
{
    if (tbui_live_wait(a)) return;
    if (!a->have_tr || line < 0 || (size_t)line >= a->tr.nlines) return;
    if (a->listen != 0) { /* the lines are of the whole recording */
        a->listen = 0;
        select_idx(a, a->view.sel);
    }
    double start = a->tr.lines[line].start - 0.3; /* a moment before: the first word whole */
    play_from(a, start < 0.0 ? 0.0 : start);
}

void tbui_listen_cycle(tb_uiapp *a)
{
    const tb_rec *r = tbui_current(a);
    if (!r || !r->stems) {
        tbui_say(a, "This recording has no channel files.", false);
        return;
    }
    a->listen = (a->listen + 1) % listen_count(r);
    select_idx(a, a->view.sel);
    tbui_sayf(a, false, "Listening to: %s", tbui_listen_name(a));
}

/* ---------------------------------------------------------------- rename, delete, copy */

/* rename, never over a file that is there (a hard link then an unlink; plain rename where the file system has
 * no hard links, after a look) */
static bool move_noreplace(const char *src, const char *dst)
{
    if (link(src, dst) == 0) {
        (void)unlink(src);
        return true;
    }
    if (errno == EPERM || errno == ENOTSUP || errno == EXDEV || errno == EMLINK) {
        if (exists(dst)) {
            errno = EEXIST;
            return false;
        }
        return rename(src, dst) == 0;
    }
    return false;
}

const tb_rec *tbui_find(const tb_uiapp *a, const char *path)
{
    for (int i = 0; i < a->recs.n; i++)
        if (tb_streq(a->recs.items[i].path, path)) return &a->recs.items[i];
    return NULL;
}

void tbui_rename(tb_uiapp *a, const char *path, const char *name)
{
    const tb_rec *r = tbui_find(a, path);
    if (!r) {
        tbui_say(a, "That recording is gone.", true);
        return;
    }
    tb_move moves[TB_MOVE_MAX];
    int n = 0;
    char why[160];
    if (!tb_recs_rename_plan(r, name, moves, &n, why, sizeof why)) {
        tbui_say(a, why, true);
        return;
    }
    if (n == 0) return;
    tbui_play_stop(a);
    a->loaded[0] = '\0';
    int done = 0;
    int err = 0;
    for (; done < n; done++)
        if (!move_noreplace(moves[done].from, moves[done].to)) {
            err = errno;
            break;
        }
    if (done < n) { /* all or nothing: what was moved goes back */
        for (int i = done - 1; i >= 0; i--) (void)move_noreplace(moves[i].to, moves[i].from);
        tbui_sayf(a, true, "Cannot rename: %s", strerror(err));
        scan_now(a);
        return;
    }
    tb_copy(a->select_next, sizeof a->select_next, moves[0].to);
    char nm[256];
    stem_of(moves[0].to, nm, sizeof nm);
    tbui_sayf(a, false, "Renamed to %s", nm);
    scan_now(a);
}

/* NAME.transcript.json -> NAME.transcript.txt */
static bool text_of(const char *json, char *out, size_t n)
{
    size_t len = strlen(json);
    static const char END[] = ".json";
    if (len < sizeof END - 1 || strcmp(json + len - (sizeof END - 1), ".json") != 0) return false;
    return snprintf(out, n, "%.*s.txt", (int)(len - (sizeof END - 1)), json) < (int)n;
}

static void trash_stage_two(tb_uiapp *a)
{
    const char *argv[6];
    int n = 0;
    argv[n++] = "gio";
    argv[n++] = "trash";
    argv[n++] = "--";
    for (int i = 0; i < 2; i++)
        if (a->trash_extra[i][0]) argv[n++] = a->trash_extra[i];
    argv[n] = NULL;
    if (run(a, KID_TRASH, argv) < 0) {
        a->trash_stage = 0;
        scan_now(a);
    }
}

void tbui_delete(tb_uiapp *a, const char *path)
{
    const tb_rec *r = tbui_find(a, path);
    if (!r) {
        tbui_say(a, "That recording is gone.", true);
        return;
    }
    if (tb_kid_running(KID_TRASH)) return;
    if (tb_streq(a->loaded, r->path) || tb_streq(a->sel_path, r->path)) {
        tbui_play_stop(a);
        a->loaded[0] = '\0';
    }
    a->trash_index = (int)(r - a->recs.items);
    tb_copy(a->trash_name, sizeof a->trash_name, r->name);
    /* its channel files and itself first; its own transcript last, and only when those went: a recording that
     * cannot go to the trash keeps its transcript */
    const char *argv[TB_MOVE_MAX + 4];
    int n = 0;
    argv[n++] = "gio";
    argv[n++] = "trash";
    argv[n++] = "--";
    for (int i = 0; i < 3; i++)
        if (r->stem_path[i][0]) argv[n++] = r->stem_path[i];
    argv[n++] = r->path;
    argv[n] = NULL;
    a->trash_extra[0][0] = a->trash_extra[1][0] = '\0';
    if (r->transcript[0]) {
        if (exists(r->transcript)) tb_copy(a->trash_extra[0], TB_PATH, r->transcript);
        char txt[TB_PATH];
        if (text_of(r->transcript, txt, sizeof txt) && exists(txt)) tb_copy(a->trash_extra[a->trash_extra[0][0] ? 1 : 0], TB_PATH, txt);
    }
    a->trash_stage = 1;
    if (run(a, KID_TRASH, argv) < 0) a->trash_stage = 0;
}

void tbui_convert(tb_uiapp *a, const char *format)
{
    if (a->copying || !a->listen_path[0]) return;
    tb_rec tmp;
    memset(&tmp, 0, sizeof tmp);
    tb_copy(tmp.path, sizeof tmp.path, a->listen_path);
    stem_of(a->listen_path, tmp.name, sizeof tmp.name);
    if (!tb_recs_copy_target(&tmp, format, a->convert_to, sizeof a->convert_to)) {
        tbui_say(a, "Cannot name the copy.", true);
        return;
    }
    const char *const argv[] = {a->prog, "convert", a->listen_path, a->convert_to, NULL};
    tbui_sayf(a, false, "Saving a copy as %s...", base_of(a->convert_to));
    a->copying = true;
    if (run(a, KID_CONVERT, argv) < 0) a->copying = false;
}

/* ---------------------------------------------------------------- the transcript */

void tbui_transcribe(tb_uiapp *a)
{
    if (tbui_live_selected(a)) {
        tbui_transcribe_live(a); /* never the old row under the cursor: it is not the recording shown */
        return;
    }
    const tb_rec *r = tbui_current(a);
    if (r) tbui_transcribe_path(a, r->path);
}

/* t while the live view of the recording being made is shown. That recording is not a file the transcriber may
 * read yet: all that can be done is to make sure it is written down when it ends (the engine reads its "transcribe"
 * setting when the recording stops, so turning it on now is enough) and to say what will happen. The live follower
 * is started by the engine at the start of a recording only: this one has it or not already. */
void tbui_transcribe_live(tb_uiapp *a)
{
    bool follower = a->scribe_seen && a->scribe_live && tb_streq(a->scribe_rec, a->st.file);
    if (!a->st.transcribe) {
        a->st.transcribe = true;
        tbui_hold(a, "transcribe");
        tbui_send(a, "set transcribe on");
        tbui_say(a, "This recording will be written down when you stop. Live text starts with the next recording.", false);
    } else if (follower) {
        tbui_say(a, "Live text is being written for this recording; it is written down in full when you stop.", false);
    } else {
        tbui_say(a, "No live text for this recording; it will be written down when you stop.", false);
    }
    a->need_frame = true;
}

void tbui_transcribe_path(tb_uiapp *a, const char *path)
{
    const tb_rec *r = tbui_find(a, path);
    if (!r) return;
    if (tb_kid_running(KID_SCRIBE)) {
        char other[256];
        stem_of(a->scribe_for, other, sizeof other);
        tbui_sayf(a, false, "Already writing down %s (x stops it).", other);
        return;
    }
    const char *argv[8];
    int n = 0;
    argv[n++] = a->prog;
    argv[n++] = "transcribe";
    argv[n++] = r->path;
    if (a->st.language[0] && !tb_streq(a->st.language, "auto")) {
        argv[n++] = "--language";
        argv[n++] = a->st.language;
    }
    argv[n] = NULL;
    tb_copy(a->scribe_for, sizeof a->scribe_for, r->path);
    tbui_sayf(a, false, "Writing down %s...", r->name);
    a->scribe_pct = 0;
    a->scribe_msg[0] = '\0';
    /* the transcription is the transcriber's work, not the window's: its own session, nothing signalled when the
     * window quits (progress comes back through RUN_DIR/scribe.json, x stops it) */
    if (tb_kid_start_detached(argv, KID_SCRIBE, on_kid_done, a) < 0) {
        kid_start_failed(a, a->prog);
        a->scribe_pct = -1;
    }
}

void tbui_transcribe_stop(tb_uiapp *a)
{
    if (tbui_live_selected(a)) {
        tbui_say(a, "This recording is still being made: nothing to stop here (stop the recording itself).", false);
        return;
    }
    const tb_rec *r = tbui_current(a);
    if (!r) return;
    if (tb_kid_running(KID_SCRIBE) && tb_streq(a->scribe_for, r->path)) {
        tb_kid_term(KID_SCRIBE);
    } else if (a->scribe_seen && a->scribe_pid > 1 && tb_streq(a->scribe_rec, r->path)) {
        /* one the engine started: the process id it wrote */
        if (kill((pid_t)a->scribe_pid, SIGTERM) != 0) tbui_say(a, "Cannot stop it.", true);
        else tbui_say(a, "Stopped writing down.", false);
    } else {
        tbui_say(a, "Nothing is being written down for this recording.", false);
    }
}

void tbui_transcript_copy(tb_uiapp *a)
{
    if (tbui_live_wait(a)) return;
    const tb_rec *r = tbui_current(a);
    if (!r || !a->have_tr || !text_of(r->transcript, a->clip_path, sizeof a->clip_path)) {
        tbui_say(a, "There is no transcript to copy.", false);
        return;
    }
    if (!exists(a->clip_path)) {
        tbui_say(a, "The transcript's text file is not there.", true);
        return;
    }
    if (tb_kid_running(KID_CLIP)) return;
    a->clip_stage = 0;
    a->clip_is_path = false;
    clip_try(a);
}

void tbui_transcript_open(tb_uiapp *a)
{
    if (tbui_live_wait(a)) return;
    const tb_rec *r = tbui_current(a);
    char txt[TB_PATH];
    if (!r || !a->have_tr || !text_of(r->transcript, txt, sizeof txt) || !exists(txt)) {
        tbui_say(a, "There is no transcript to open.", false);
        return;
    }
    detached(a, "xdg-open", txt);
}

void tbui_share(tb_uiapp *a, const char *path, unsigned kinds)
{
    if (tb_kid_running(KID_SHARE)) {
        tbui_say(a, "Already making share files.", false);
        return;
    }
    const tb_rec *r = tbui_find(a, path);
    if (!r) {
        tbui_say(a, "That recording is gone.", true);
        return;
    }
    const char *argv[8];
    int n = 0;
    argv[n++] = a->prog;
    argv[n++] = "share";
    argv[n++] = r->path;
    argv[n++] = "--json";
    if (kinds & TB_SHARE_HTML) argv[n++] = "--html";
    if (kinds & TB_SHARE_VIDEO) argv[n++] = "--video";
    if (kinds & TB_SHARE_SUBS) argv[n++] = "--subtitles";
    argv[n] = NULL;
    a->share_page[0] = a->share_path[0] = a->share_said[0] = '\0';
    a->share_stopping = false;
    tb_copy(a->share_name, sizeof a->share_name, r->name);
    a->share_t0 = a->now;
    tbui_sayf(a, false, "Making share files for %s... (S stops it)", r->name);
    a->msg_until = a->now + 86400.0; /* it stays (and counts) while the files are made: a long meeting takes a minute or more */
    (void)run(a, KID_SHARE, argv);
}

void tbui_share_open(tb_uiapp *a)
{
    if (!a->share_page[0] || !exists(a->share_page)) {
        tbui_say(a, "The page is gone.", true);
        return;
    }
    detached(a, "xdg-open", a->share_page);
}

void tbui_share_folder(tb_uiapp *a)
{
    char dir[TB_PATH];
    if (!a->share_path[0] || !tb_copy(dir, sizeof dir, a->share_path)) return;
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    if (slash == dir) slash[1] = '\0';
    else *slash = '\0';
    detached(a, "xdg-open", dir);
}

void tbui_share_copy_path(tb_uiapp *a)
{
    if (!a->share_path[0]) return;
    if (tb_kid_running(KID_CLIP)) return;
    /* the clipboard tools read a file: the path goes into a private temp one */
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !dir[0]) dir = "/tmp";
    char tmp[TB_PATH];
    if (snprintf(tmp, sizeof tmp, "%s/tapebox-path-XXXXXX", dir) < (int)sizeof tmp) {
        int fd = mkstemp(tmp);
        size_t len = strlen(a->share_path);
        if (fd >= 0) {
            bool ok = write(fd, a->share_path, len) == (ssize_t)len;
            close(fd);
            if (ok) {
                tb_copy(a->clip_tmp, sizeof a->clip_tmp, tmp);
                tb_copy(a->clip_path, sizeof a->clip_path, tmp);
                a->clip_stage = 0;
                a->clip_is_path = true;
                clip_try(a);
                return;
            }
            unlink(tmp);
        }
    }
    osc52_send(a, a->share_path, strlen(a->share_path), false, "path");
}

void tbui_speaker_rename(tb_uiapp *a, const char *path, const char *id, const char *name, bool remember)
{
    const tb_rec *r = tbui_find(a, path);
    if (!r) {
        tbui_say(a, "That recording is gone.", true);
        return;
    }
    if (!id[0] || !name[0]) return;
    const char *argv[8];
    int n = 0;
    argv[n++] = a->prog;
    argv[n++] = "transcribe";
    argv[n++] = "--name";
    argv[n++] = r->path;
    argv[n++] = id;
    argv[n++] = name;
    if (remember) argv[n++] = "--remember";
    argv[n] = NULL;
    snprintf(a->speaker_msg, sizeof a->speaker_msg, "Renamed to %.60s%s", name, remember ? ", and the voice remembered" : "");
    run(a, KID_NAME, argv);
}

void tbui_open_folder(tb_uiapp *a)
{
    if (!a->st.folder[0]) return;
    if (!tb_mkdirs(a->st.folder, 0755)) {
        tbui_sayf(a, true, "Cannot make %s", a->st.folder);
        return;
    }
    detached(a, "xdg-open", a->st.folder);
}

/* what the transcriber at work says (a file in the run directory), and what it left behind */
void tbui_scribe_tick(tb_uiapp *a)
{
    if (a->share_t0 > 0 && tb_kid_running(KID_SHARE) && !a->share_stopping) {
        int el = (int)(a->now - a->share_t0);
        if (el >= 2) {
            tbui_sayf(a, false, "Making share files for %s... %d:%02d so far (S stops it)", a->share_name, el / 60, el % 60);
            a->msg_until = a->now + 86400.0;
        }
    }
    if (a->peak_retry_at > 0 && a->now >= a->peak_retry_at) {
        a->peak_retry_at = 0;
        want_peaks(a);
    }
    if (a->now < a->scribe_at) return;
    bool own = tb_kid_running(KID_SCRIBE);
    a->scribe_at = a->now + (a->scribe_seen || own || a->tr_live || a->st.state != TB_IDLE ? 0.5 : 2.0);
    tb_scribe_info si;
    bool have = tb_scribe_read(a->run_dir, &si);
    int was = a->scribe_pct;
    bool live = have && tb_streq(si.state, "live");
    bool was_finishing = a->scribe_finishing;
    int was_behind = a->live_behind;
    if (have && (live || tb_streq(si.state, "working"))) {
        a->scribe_seen = true;
        a->scribe_fail[0] = '\0'; /* a failed live pass the full pass took over from: not an error */
        a->scribe_pid = si.pid;
        tb_copy(a->scribe_rec, sizeof a->scribe_rec, si.recording);
        a->scribe_pct = live ? -1 : si.percent;
        a->scribe_live = live && !si.msg[0]; /* a message instead: it writes nothing down live (no light model) */
        a->live_behind = live ? (int)lround(si.seconds_recorded - si.seconds_done) : -1;
        if (live && a->live_behind < 0) a->live_behind = 0;
        tb_live_files lf;
        a->scribe_finishing = !live && tb_live_files_for(si.recording, &lf) && access(lf.json, F_OK) == 0;
        const tb_rec *cur = sel_rec(a);
        if (live || (cur && tb_streq(cur->path, si.recording))) a->scribe_msg[0] = '\0';
        else {
            char nm[96];
            stem_of(si.recording, nm, sizeof nm);
            snprintf(a->scribe_msg, sizeof a->scribe_msg, "(%.60s)", nm);
        }
    } else if (have && a->scribe_seen && tb_streq(si.state, "failed") && tb_scribe_alive(si.pid)) {
        /* the live pass failed and the same process goes on with the full pass: "failed" stands in the file for a
         * moment before "working" replaces it. Not an error yet: kept, and told if the process leaves without doing better
         * (it may take scribe.json with it). Nothing live or at work is shown meanwhile */
        tb_copy(a->scribe_fail, sizeof a->scribe_fail, si.msg[0] ? si.msg : "the transcriber stopped");
        a->scribe_finishing = false;
        a->scribe_live = false;
        a->live_behind = -1;
        if (!own) a->scribe_pct = -1;
    } else {
        if (a->scribe_seen) { /* it ended since we looked: the transcript may be there now */
            a->scribe_seen = false;
            const char *why = have && tb_streq(si.state, "failed") && si.msg[0] ? si.msg : have && tb_streq(si.state, "done") ? "" : a->scribe_fail;
            if (why[0]) tbui_sayf(a, true, "Cannot write it down: %s", why);
            tbui_scan_soon(a);
        }
        a->scribe_fail[0] = '\0';
        a->scribe_finishing = false;
        a->scribe_live = false;
        a->live_behind = -1;
        if (!own) a->scribe_pct = -1;
    }
    /* new lines; a live file that appeared since (the follower writes its first one a while after the start); and
     * the live view that is over. A stat per half second while recording: the file is read only when it changed */
    if (a->tr_live || a->scribe_finishing || was_finishing || live || a->st.state != TB_IDLE) load_transcript(a);
    if (a->scribe_pct != was || a->live_behind != was_behind || a->scribe_finishing != was_finishing || a->tr_live) a->need_frame = true;
}
