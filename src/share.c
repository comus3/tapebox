#include "share.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "files.h"
#include "paths.h"
#include "sharehtml.h"
#include "subs.h"
#include "transcript.h"

/* snprintf that says it when the text was cut (a path or a message may be longer than its place: it is cut,
 * never overrun) */
static bool bprintf(char *out, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static bool bprintf(char *out, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out, n, fmt, ap);
    va_end(ap);
    return w >= 0 && (size_t)w < n;
}

bool tb_share_parse(int argc, char **argv, tb_share_opts *o, char *why, size_t n)
{
    memset(o, 0, sizeof *o);
    why[0] = '\0';
    bool has_to = false; /* to == 0 means "to the end", so a given 0 must be told apart */
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        bool has_arg = i + 1 < argc;
        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            o->help = true;
            return true;
        } else if (strcmp(a, "--subtitles") == 0) {
            o->kinds |= TB_SHARE_SUBS;
        } else if (strcmp(a, "--html") == 0) {
            o->kinds |= TB_SHARE_HTML;
        } else if (strcmp(a, "--video") == 0) {
            o->kinds |= TB_SHARE_VIDEO;
        } else if (strcmp(a, "--json") == 0) {
            o->json = true;
        } else if (strcmp(a, "--open") == 0) {
            o->open = true;
        } else if (strcmp(a, "--out") == 0 || strcmp(a, "--from") == 0 || strcmp(a, "--to") == 0) {
            if (!has_arg) {
                (void)bprintf(why, n, "%s needs a value", a);
                return false;
            }
            const char *v = argv[++i];
            if (strcmp(a, "--out") == 0) {
                o->out_dir = v;
            } else if (!tb_clock_parse(v, a[2] == 'f' ? &o->from : &o->to)) {
                (void)bprintf(why, n, "%s: not a time (use 75, 1:15 or 0:01:15): %s", a, v);
                return false;
            } else if (a[2] == 't') {
                has_to = true;
            }
        } else if (a[0] == '-' && a[1] != '\0') {
            (void)bprintf(why, n, "unknown option %s", a);
            return false;
        } else if (o->file) {
            (void)bprintf(why, n, "one recording at a time (got %s and %s)", o->file, a);
            return false;
        } else {
            o->file = a;
        }
    }
    if (!o->file) {
        (void)bprintf(why, n, "which recording? usage: %s", TB_SHARE_USAGE);
        return false;
    }
    if (has_to && o->to <= o->from) {
        (void)bprintf(why, n, "--to must come after --from");
        return false;
    }
    return true;
}

int tb_share_exit_code(const tb_share_report *r)
{
    if (r->error[0]) return 1;
    return r->nskipped > 0 ? 2 : 0;
}

static void put_json_str(FILE *f, const char *s)
{
    char buf[TB_PATH * 6 + 8];
    tb_buf b;
    tb_buf_init(&b, buf, sizeof buf);
    tb_buf_json(&b, s);
    fputs(buf, f);
}

void tb_share_report_json(const tb_share_report *r, FILE *f)
{
    bool ok = r->error[0] == '\0';
    fputs(ok ? "{\"ok\":true," : "{\"ok\":false,", f);
    if (ok) {
        fputs("\"recording\":", f);
        put_json_str(f, r->recording);
        fprintf(f, ",\"transcript\":%s", r->transcript ? "true" : "false");
    } else {
        fputs("\"error\":", f);
        put_json_str(f, r->error);
    }
    fputs(",\"made\":[", f);
    for (int i = 0; i < r->nmade; i++) {
        fprintf(f, "%s{\"kind\":", i ? "," : "");
        put_json_str(f, r->made[i].kind);
        fputs(",\"path\":", f);
        put_json_str(f, r->made[i].path);
        fprintf(f, ",\"bytes\":%lld}", r->made[i].bytes);
    }
    fputs("],\"skipped\":[", f);
    for (int i = 0; i < r->nskipped; i++) {
        fprintf(f, "%s{\"kind\":", i ? "," : "");
        put_json_str(f, r->skipped[i].kind);
        fputs(",\"why\":", f);
        put_json_str(f, r->skipped[i].why);
        fputc('}', f);
    }
    fputs("],\"notes\":[", f);
    for (int i = 0; i < (ok ? r->nnotes : 0); i++) { /* a failed run reports its error, not its notes */
        if (i) fputc(',', f);
        put_json_str(f, r->notes[i]);
    }
    fputs("]}\n", f);
}

/* 1m02.5s, 0m05s, 1h02m03s: units, so a name never reads as a version number or as H.MM.SS; the tenth is
 * kept when the time is not a whole second, so two parts under a second apart do not get the same name and
 * one silently replace the other */
static void range_time(double t, char *out, size_t n)
{
    long tenths_all = (long)(t * 10.0 + 1e-6);
    long whole = tenths_all / 10, tenths = tenths_all % 10;
    long h = whole / 3600, m = (whole / 60) % 60, sec = whole % 60;
    char frac[4] = "";
    if (tenths > 0) snprintf(frac, sizeof frac, ".%ld", tenths);
    if (h > 0)
        snprintf(out, n, "%ldh%02ldm%02ld%ss", h, m, sec, frac);
    else
        snprintf(out, n, "%ldm%02ld%ss", m, sec, frac);
}

bool tb_share_out_name(const char *dir, const char *stem, double from, double to, const char *ext, char *out, size_t n)
{
    if (from > 0.0 || to > 0.0) {
        char a[32], b[32];
        range_time(from, a, sizeof a);
        if (to > 0.0)
            range_time(to, b, sizeof b);
        else
            tb_copy(b, sizeof b, "end");
        return bprintf(out, n, "%s/%s (%s-%s).%s", dir, stem, a, b, ext);
    } else {
        return bprintf(out, n, "%s/%s.%s", dir, stem, ext);
    }
}

static void add_note(tb_share_report *r, const char *text)
{
    if (r->nnotes >= (int)(sizeof r->notes / sizeof r->notes[0])) return;
    tb_copy(r->notes[r->nnotes++], sizeof r->notes[0], text);
}

static void add_skip(tb_share_report *r, const char *kind, const char *why)
{
    if (r->nskipped >= 4) return;
    tb_copy(r->skipped[r->nskipped].kind, sizeof r->skipped[0].kind, kind);
    tb_copy(r->skipped[r->nskipped].why, sizeof r->skipped[0].why, why);
    r->nskipped++;
}

static void add_made(tb_share_report *r, const char *kind, const char *path)
{
    if (r->nmade >= 4) return;
    struct stat st;
    tb_share_made *m = &r->made[r->nmade++];
    tb_copy(m->kind, sizeof m->kind, kind);
    tb_copy(m->path, sizeof m->path, path);
    m->bytes = stat(path, &st) == 0 ? (long long)st.st_size : 0;
}

/* Set by TERM, INT and HUP (no SA_RESTART: a blocked read or write comes back at once). Every long step looks
 * at it; the run then removes its temp folder and ends with 128 + the signal. */
static volatile sig_atomic_t stop;
/* the ffmpeg this run started and has not reaped yet (0: none): the handler stops it at once, by its pid
 * only. It is cleared before the child is reaped, so the pid can never belong to another process here. */
static volatile sig_atomic_t child;

static void on_signal(int sig)
{
    int saved = errno; /* the interrupted code may be about to look at errno */
    stop = sig;
    pid_t c = (pid_t)child;
    if (c > 0) kill(c, SIGTERM); /* async-signal-safe */
    errno = saved;
}

static void catch_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    /* a parent that ignored SIGCHLD would hand that on: children would be reaped behind our back, the waits
     * would fail and a pid kept in `child` could be given to another process */
    signal(SIGCHLD, SIG_DFL);
}

/* Everything is written into a hidden folder beside the outputs, then renamed over the final name: a file
 * under its final name is always whole. These are the only names a run puts in it. */
static const char *const tmp_names[] = {"audio.opus", "audio.mp3", "page.html", "subs.ass", "subs.srt",
                                        "frame.png", "rest.png", "video.mp4", "ffmpeg.log"};

static void tmp_clean(const char *tmp, const char *stem, const tb_share_opts *o)
{
    if (!tmp[0]) return;
    char p[TB_PATH];
    for (size_t i = 0; i < sizeof tmp_names / sizeof tmp_names[0]; i++)
        if (bprintf(p, sizeof p, "%s/%s", tmp, tmp_names[i])) unlink(p);
    for (int i = 0; i < 2; i++)
        if (tb_share_out_name(tmp, stem, o->from, o->to, i ? "vtt" : "srt", p, sizeof p)) unlink(p);
    rmdir(tmp); /* only what this run could have made, never a recursive delete */
}

typedef bool (*writer_fn)(FILE *, const tb_cues *);

/* writes DIR/NAME.EXT whole or not at all: into the run's temp folder, then renamed over the final name */
static bool make_file(tb_share_report *r, const char *tmp, const char *outdir, const char *stem,
                      const tb_share_opts *o, const char *ext, writer_fn write, const tb_cues *cues)
{
    char final[TB_PATH], part[TB_PATH];
    if (!tb_share_out_name(outdir, stem, o->from, o->to, ext, final, sizeof final) ||
        !tb_share_out_name(tmp, stem, o->from, o->to, ext, part, sizeof part)) {
        (void)bprintf(r->error, sizeof r->error, "the file name is too long");
        return false;
    }
    errno = 0; /* so that the message below never shows an older error */
    FILE *f = fopen(part, "w");
    bool ok = f != NULL;
    if (f) {
        ok = write(f, cues) && fflush(f) == 0 && fsync(fileno(f)) == 0;
        ok = fclose(f) == 0 && ok;
    }
    if (!ok || rename(part, final) != 0) {
        (void)bprintf(r->error, sizeof r->error, "cannot write %s.%s: %s", stem, ext, strerror(errno ? errno : EIO));
        unlink(part);
        return false;
    }
    add_made(r, ext, final);
    return true;
}

/* the lines of the part being shared, shifted to its start; lines past the audio's end are no use */
static bool cut_range(const tb_transcript *tr, const tb_share_opts *o, double length, tb_transcript *out)
{
    double to = o->to > 0.0 && o->to < length ? o->to : length;
    return tb_transcript_cut(tr, o->from, to, out);
}

static void make_subtitles(tb_share_report *r, const tb_share_opts *o, const char *tmp, const char *outdir,
                           const char *stem, const tb_transcript *tr, double length)
{
    if (!tr) {
        add_skip(r, "srt", "no transcript: run \"tapebox transcribe FILE\" first");
        add_skip(r, "vtt", "no transcript: run \"tapebox transcribe FILE\" first");
        return;
    }
    tb_transcript cut;
    tb_cues cues;
    if (!cut_range(tr, o, length, &cut)) {
        (void)bprintf(r->error, sizeof r->error, "out of memory");
        return;
    }
    bool built = tb_cues_build(&cues, &cut);
    tb_transcript_free(&cut);
    if (!built) {
        (void)bprintf(r->error, sizeof r->error, "out of memory");
    } else if (cues.n == 0) {
        add_skip(r, "srt", "the transcript says nothing in this range");
        add_skip(r, "vtt", "the transcript says nothing in this range");
    } else if (make_file(r, tmp, outdir, stem, o, "srt", tb_sub_write_srt, &cues)) {
        /* if the second file fails the first stays, and the report says ok:false with it in "made" */
        make_file(r, tmp, outdir, stem, o, "vtt", tb_sub_write_vtt, &cues);
    }
    tb_cues_free(&cues);
}

#define TB_PAGE_BARS 800

/* TMP/audio.opus (mono; TMP/audio.mp3 where MP3 takes the rate as it is): the part shared, encoded small, for
 * the page and the video both. Sets *opus to the format made. */
static bool encode_audio(tb_share_report *r, const tb_share_opts *o, const char *tmp, const tb_file_info *info,
                         char *audio, size_t n, bool *opus)
{
    char err[TB_PATH + 128];
    SF_INFO probe;
    /* MP3 where it takes the recording's rate as it is (44.1 kHz: no resampling), else Opus, which the encoder
     * feeds from a resampled copy at 48 kHz when the rate is not one it takes (88.2, 96, 192 kHz, 7000 Hz) */
    *opus = tb_sf_info(TB_FMT_OPUS, info->rate, 1, &probe) || !tb_sf_info(TB_FMT_MP3, info->rate, 1, &probe);
    if (!bprintf(audio, n, "%s/audio.%s", tmp, *opus ? "opus" : "mp3")) {
        (void)bprintf(r->error, sizeof r->error, "the file name is too long");
        return false;
    }
    bool encoded = tb_file_encode_part(o->file, audio, o->from, o->to, true, &stop, err, sizeof err);
    if (!encoded && *opus && !stop) { /* an Opus this libsndfile cannot make after all: MP3 takes more rates */
        *opus = false;
        encoded = bprintf(audio, n, "%s/audio.mp3", tmp) &&
                  tb_file_encode_part(o->file, audio, o->from, o->to, true, &stop, err, sizeof err);
    }
    if (!encoded && !stop) { /* the subtitles need no audio: only the page and the video are given up */
        char why[TB_PATH + 160];
        (void)bprintf(why, sizeof why, "cannot encode the audio: %s", err);
        if (o->kinds & TB_SHARE_HTML) add_skip(r, "html", why);
        if (o->kinds & TB_SHARE_VIDEO) add_skip(r, "video", why);
    }
    return encoded;
}

/* NAME.html: the encoded part, its waveform and the transcript, all inside one page */
static void make_html(tb_share_report *r, const tb_share_opts *o, const char *tmp, const char *outdir,
                      const char *stem, const tb_transcript *tr, const tb_file_info *info, const char *audio,
                      bool opus)
{
    char page[TB_PATH], final[TB_PATH], err[TB_PATH + 128];
    if (!bprintf(page, sizeof page, "%s/page.html", tmp) ||
        !tb_share_out_name(outdir, stem, o->from, o->to, "html", final, sizeof final)) {
        (void)bprintf(r->error, sizeof r->error, "the file name is too long");
        return;
    }
    static float peaks[TB_PAGE_BARS];
    tb_file_info got;
    if (!tb_file_peaks(audio, TB_PAGE_BARS, peaks, &got, err, sizeof err)) {
        (void)bprintf(r->error, sizeof r->error, "cannot read the encoded audio: %s", err);
        return;
    }
    tb_transcript cut;
    if (tr && !cut_range(tr, o, info->seconds, &cut)) {
        (void)bprintf(r->error, sizeof r->error, "out of memory");
        return;
    }
    char date[40] = "";
    struct stat st;
    struct tm tm;
    if (stat(o->file, &st) == 0 && localtime_r(&st.st_mtime, &tm)) strftime(date, sizeof date, "%Y-%m-%d %H:%M", &tm);
    const char *language = !tr ? "" : tr->language_name[0] ? tr->language_name : tr->language;
    tb_page p = {.title = stem, .date = date, .language = language, .seconds = got.seconds, .tr = tr ? &cut : NULL,
                 .peaks = peaks, .npeaks = TB_PAGE_BARS, .mime = opus ? "audio/ogg; codecs=opus" : "audio/mpeg"};
    errno = 0;
    p.audio = fopen(audio, "rb");
    FILE *f = p.audio ? fopen(page, "w") : NULL;
    bool ok = f != NULL;
    err[0] = '\0';
    if (f) {
        ok = tb_page_write(f, &p, err, sizeof err) && fflush(f) == 0 && fsync(fileno(f)) == 0;
        ok = fclose(f) == 0 && ok;
    }
    if (p.audio) fclose(p.audio);
    if (tr) tb_transcript_free(&cut);
    if (stop) return;
    if (!ok || rename(page, final) != 0) {
        (void)bprintf(r->error, sizeof r->error, "cannot write %s.html: %s", stem,
                      err[0] ? err : strerror(errno ? errno : EIO));
        return;
    }
    add_made(r, "html", final);
    if (!tr) add_note(r, "no transcript: run \"tapebox transcribe FILE\" first, then share again");
}

/* ---- the video: ffmpeg draws the frame, burns the subtitles in and packs an MP4 that chats play inline ---- */

/* whether a listing (`ffmpeg -filters` / `-encoders`) has NAME as its second column: " .. subtitles V->V" */
static bool listed(const char *list, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = list; p && *p;) {
        const char *eol = strchr(p, '\n');
        const char *end = eol ? eol : p + strlen(p);
        const char *w = p;
        while (w < end && *w == ' ') w++;
        while (w < end && *w != ' ') w++; /* the flags */
        while (w < end && *w == ' ') w++;
        if ((size_t)(end - w) >= n && strncmp(w, name, n) == 0 && (w + n == end || w[n] == ' ' || w[n] == '\t'))
            return true;
        p = eol ? eol + 1 : NULL;
    }
    return false;
}

const char *tb_ffmpeg_lacks(const char *filters, const char *encoders)
{
    if (!listed(encoders, "libx264")) return "libx264";
    if (!listed(encoders, "aac")) return "the aac encoder";
    if (!listed(encoders, "mov_text")) return "the mov_text encoder";
    if (!listed(filters, "subtitles")) return "the subtitles filter (libass)";
    if (!listed(filters, "showwavespic")) return "the showwavespic filter";
    /* the frame and the play head need these too; most are old, gradients came with FFmpeg 4.4 */
    static const char *const more[][2] = {
        {"gradients", "the gradients filter"},     {"geq", "the geq filter"},
        {"alphamerge", "the alphamerge filter"},   {"gblur", "the gblur filter"},
        {"colorchannelmixer", "the colorchannelmixer filter"},
        {"maskedmerge", "the maskedmerge filter"}, {"dynaudnorm", "the dynaudnorm filter"},
        {"drawbox", "the drawbox filter"},         {"overlay", "the overlay filter"},
        {"color", "the color source"},
    };
    for (size_t i = 0; i < TB_LEN(more); i++)
        if (!listed(filters, more[i][0])) return more[i][1];
    return NULL;
}

void tb_share_size_note(const char *name, long long bytes, char *out, size_t n)
{
    if (n == 0) return;
    out[0] = '\0';
    if (bytes <= TB_SHARE_CHAT_BYTES) return;
    (void)bprintf(out, n, "%s is %.1f MB, over the 10 MB many chats take: share a part with --from MM:SS --to MM:SS",
                  name, (double)bytes / (1024.0 * 1024.0));
}

/* whether PROG is an executable file in a folder of $PATH */
static bool in_path(const char *prog)
{
    const char *path = getenv("PATH");
    char p[TB_PATH], fallback[256] = "/bin:/usr/bin";
    if (!path) { /* what posix_spawnp searches then */
        size_t k = confstr(_CS_PATH, fallback, sizeof fallback);
        if (k == 0 || k > sizeof fallback) tb_copy(fallback, sizeof fallback, "/bin:/usr/bin");
        path = fallback;
    }
    for (const char *d = path; *d;) {
        const char *colon = strchr(d, ':');
        size_t len = colon ? (size_t)(colon - d) : strlen(d);
        if (len > 0 && bprintf(p, sizeof p, "%.*s/%s", (int)len, d, prog) && access(p, X_OK) == 0) return true;
        if (!colon) break;
        d = colon + 1;
    }
    return false;
}

#define TB_FF_KILL_AFTER 3.0   /* seconds an ffmpeg asked to stop gets before SIGKILL */
#define TB_FF_PROBE_LIMIT 30.0 /* seconds for `ffmpeg -filters`: it answers at once */
/* an ffmpeg that wedges (one did, on a bad option mix) must not hang a --json caller for ever: the encode
 * runs at many times real speed, so ten times the length plus a minute is far past any honest run */
#define TB_FF_LIMIT(len) (60.0 + 10.0 * (len))

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* waits for the child `pid`; a stop, or more than limit seconds (> 0; *late then says so), sends it TERM
 * (KILL if it lingers). The exit status, -1 on a wait error.
 * waitid(WNOWAIT) sees the end first, `child` is cleared, and only then is it reaped: the handler never
 * signals a pid that may have been given to somebody else. */
static int wait_child(pid_t pid, double limit, bool *late)
{
    double asked = 0.0, start = now_s();
    *late = false;
    while (true) {
        siginfo_t si;
        memset(&si, 0, sizeof si);
        if (waitid(P_PID, (id_t)pid, &si, WEXITED | WNOWAIT | WNOHANG) != 0 && errno != EINTR) {
            child = 0;
            return -1;
        }
        if (si.si_pid == pid) break;
        if (!*late && limit > 0.0 && now_s() - start > limit) *late = true; /* wedged: stopped as on a signal */
        if (stop || *late) {
            if (asked == 0.0) {
                kill(pid, SIGTERM);
                asked = now_s();
            } else if (now_s() - asked > TB_FF_KILL_AFTER) {
                kill(pid, SIGKILL);
            }
        }
        struct timespec ts = {0, 20 * 1000 * 1000};
        nanosleep(&ts, NULL); /* a signal cuts it short: fine */
    }
    child = 0;
    int st = 0;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return st;
}

/* starts ffmpeg ARGV in the folder dir (NULL: here), stdin /dev/null; stdout into out_fd (-1: /dev/null),
 * stderr appended to dir/ffmpeg.log (NULL dir: /dev/null). 0 or an errno. */
static int spawn_ffmpeg(const char *dir, char *const argv[], int out_fd, pid_t *pid)
{
    posix_spawn_file_actions_t fa;
    int e = posix_spawn_file_actions_init(&fa);
    if (e != 0) return e;
    if (dir) e = posix_spawn_file_actions_addchdir_np(&fa, dir);
    if (!e) e = posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (!e && out_fd >= 0) e = posix_spawn_file_actions_adddup2(&fa, out_fd, STDOUT_FILENO);
    if (!e && out_fd < 0) e = posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    if (!e)
        e = posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, dir ? "ffmpeg.log" : "/dev/null",
                                             O_WRONLY | O_CREAT | O_APPEND, 0600);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_t at;
    bool have_at = !e && (e = posix_spawnattr_init(&at)) == 0;
    if (have_at) {
        /* the child starts with no signal blocked, whatever this program blocks */
        e = posix_spawnattr_setsigmask(&at, &none);
        if (!e) e = posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK);
    }
    if (!e) {
        e = posix_spawnp(pid, "ffmpeg", &fa, &at, argv, environ);
        if (!e) {
            child = (sig_atomic_t)*pid;
            if (stop) kill(*pid, SIGTERM); /* a signal that came while it was being started */
        }
    }
    if (have_at) posix_spawnattr_destroy(&at);
    posix_spawn_file_actions_destroy(&fa);
    return e;
}

/* `ffmpeg -hide_banner FLAG`'s whole output, malloc'd; NULL when it cannot be run */
static char *ffmpeg_list(const char *flag)
{
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) != 0) return NULL;
    char *const argv[] = {(char *)(uintptr_t) "ffmpeg", (char *)(uintptr_t) "-nostdin",
                          (char *)(uintptr_t) "-hide_banner", (char *)(uintptr_t)flag, NULL};
    pid_t pid;
    int e = spawn_ffmpeg(NULL, argv, fd[1], &pid);
    close(fd[1]);
    if (e != 0) {
        close(fd[0]);
        return NULL;
    }
    size_t len = 0, cap = 64 * 1024;
    char *buf = malloc(cap);
    double began = now_s();
    bool hung = false;
    while (buf) {
        /* a probe that stays silent without closing its output is bounded too: wait for data in short
         * slices, and give up past the limit (or on a stop) */
        struct pollfd pf = {.fd = fd[0], .events = POLLIN};
        int ready = poll(&pf, 1, 100);
        if (ready < 0 && errno != EINTR) break;
        if (stop || now_s() - began > TB_FF_PROBE_LIMIT) {
            hung = true;
            break;
        }
        if (ready <= 0) continue;
        if (len + 1 == cap) {
            char *grown = cap < (8u << 20) ? realloc(buf, cap * 2) : NULL; /* a listing is ~50 KB */
            if (!grown) {
                free(buf);
                buf = NULL;
                break;
            }
            buf = grown;
            cap *= 2;
        }
        ssize_t got = read(fd[0], buf + len, cap - 1 - len);
        if (got < 0 && errno == EINTR && !stop) continue;
        if (got <= 0) break;
        len += (size_t)got;
    }
    close(fd[0]);
    bool late;
    int st = wait_child(pid, hung ? 0.001 : TB_FF_PROBE_LIMIT, &late); /* hung: stopped at once, as on a signal */
    if (buf) buf[len] = '\0';
    if (!buf || hung || stop || st < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        free(buf);
        return NULL;
    }
    return buf;
}

/* the line of an ffmpeg log that says why it failed: the first that names a missing filter or option (at
 * -loglevel error, ffmpeg follows "No such filter: 'x'" with a generic "Error : Filter not found"), else the
 * last; "" when the log is empty or missing */
static void ffmpeg_reason(const char *log, char *out, size_t n)
{
    static const char *const named[] = {"No such filter", "Option not found", "not found for", "Error applying option",
                                        "Unrecognized option", "Unknown encoder", "Unknown decoder",
                                        "Could not set non-existent option", "Error setting option"};
    char line[400];
    bool found = false;
    out[0] = '\0';
    FILE *f = fopen(log, "r");
    while (f && !found && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!line[0]) continue;
        tb_copy(out, n, line);
        for (size_t i = 0; i < TB_LEN(named); i++) found = found || strstr(line, named[i]) != NULL;
    }
    if (f) fclose(f);
}

/* runs one ffmpeg inside tmp, for at most limit seconds; on failure r->error says why, from its log */
static bool run_ffmpeg(tb_share_report *r, const char *tmp, char *const argv[], double limit)
{
    pid_t pid;
    int e = spawn_ffmpeg(tmp, argv, -1, &pid);
    if (e != 0) {
        (void)bprintf(r->error, sizeof r->error, "cannot start ffmpeg: %s", strerror(e));
        return false;
    }
    bool late;
    int st = wait_child(pid, limit, &late);
    if (stop) return false;
    if (late) {
        (void)bprintf(r->error, sizeof r->error, "ffmpeg did not finish within %.0f s: stopped", limit);
        return false;
    }
    if (st >= 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0) return true;
    char last[400] = "", log[TB_PATH];
    if (bprintf(log, sizeof log, "%s/ffmpeg.log", tmp)) ffmpeg_reason(log, last, sizeof last);
    if (!last[0]) {
        if (st >= 0 && WIFSIGNALED(st))
            (void)bprintf(last, sizeof last, "killed by signal %d", WTERMSIG(st));
        else
            tb_copy(last, sizeof last, st >= 0 && WIFEXITED(st) ? "it said nothing" : "cannot wait for it");
    }
    (void)bprintf(r->error, sizeof r->error, "ffmpeg failed: %s", last);
    return false;
}

/* NULL when ffmpeg can make the video, else why not */
static const char *video_why_not(char *why, size_t n)
{
    if (!in_path("ffmpeg")) return "ffmpeg is not installed: install it to make a video";
    char *filters = ffmpeg_list("-filters"), *encoders = filters ? ffmpeg_list("-encoders") : NULL;
    const char *lacks = filters && encoders ? tb_ffmpeg_lacks(filters, encoders) : NULL;
    bool ran = filters && encoders;
    free(filters);
    free(encoders);
    if (!ran) return "ffmpeg did not run (ffmpeg -filters or -encoders failed)";
    if (!lacks) return NULL;
    if (strncmp(lacks, "the ", 4) == 0) lacks += 4; /* "this ffmpeg has no aac encoder" */
    (void)bprintf(why, n, "this ffmpeg has no %s", lacks);
    return why;
}

typedef bool (*ass_fn)(FILE *, const tb_cues *, const tb_transcript *, const char *, double);

static bool write_tmp(const char *tmp, const char *name, const tb_cues *c, const tb_transcript *t,
                      const char *title, double seconds, ass_fn ass)
{
    char p[TB_PATH];
    if (!bprintf(p, sizeof p, "%s/%s", tmp, name)) return false;
    FILE *f = fopen(p, "w");
    if (!f) return false;
    bool ok = ass ? ass(f, c, t, title, seconds) : tb_sub_write_srt(f, c);
    return fclose(f) == 0 && ok;
}

/* The frame, drawn once (two pictures that differ only in the waveform: played, in the page's gradient with
 * a glow; still to come, faint): the palette's background with two soft glows, a glass panel, the waveform
 * normalised so a quiet recording still fills it. */
static const char frame_graph[] =
    "color=c=0x140f22:s=1280x720:d=1,format=rgb24,"
    "geq=r='20+34*exp(-(pow(X-1080,2)+pow(Y-60,2))/160000)+6*exp(-(pow(X-120,2)+pow(Y-700,2))/200000)'"
    ":g='15+14*exp(-(pow(X-1080,2)+pow(Y-60,2))/160000)+26*exp(-(pow(X-120,2)+pow(Y-700,2))/200000)'"
    ":b='34+56*exp(-(pow(X-1080,2)+pow(Y-60,2))/160000)+38*exp(-(pow(X-120,2)+pow(Y-700,2))/200000)',"
    "drawbox=x=40:y=290:w=1200:h=220:color=0xc8bee6@0.06:t=fill,"
    "drawbox=x=40:y=290:w=1200:h=220:color=0xc8bee6@0.18:t=1,split[bg][bg2];"
    "[0:a]aformat=channel_layouts=mono,aresample=2000,dynaudnorm=f=250:g=15,"
    "showwavespic=s=1160x180:split_channels=0:scale=sqrt:draw=full:filter=peak:colors=white,format=gray,"
    "split[m][m2];"
    "gradients=s=1160x180:c0=0x6e28c8:c1=0xbe46e6:c2=0xff6ec8:c3=0x78dcff:nb_colors=4:x0=0:y0=90:x1=1160:y1=90"
    ":speed=0:d=1,format=rgba[g];"
    "[g][m]alphamerge,split[w][w2];[w2]gblur=sigma=10,colorchannelmixer=aa=0.8[glow];"
    "[bg][glow]overlay=50:310[b1];[b1][w]overlay=50:310,format=rgb24[played];"
    "color=c=0xc8bee6:s=1160x180:d=1,format=rgba[l];[l][m2]alphamerge,colorchannelmixer=aa=0.28[u];"
    "[bg2][u]overlay=50:310,format=rgb24[rest]";

/* NAME.mp4: the frame, a play head moving over the waveform, the subtitles burned in (and a soft mov_text
 * track besides), H.264 at 5 frames a second and AAC: what Discord, Teams and phones play inline. The sound is
 * mono speech, so 64 kbit/s: the audio is most of the file, and this keeps 20 minutes under 10 MB. */
static void make_video(tb_share_report *r, const tb_share_opts *o, const char *tmp, const char *outdir,
                       const char *stem, const tb_transcript *tr, double length, const char *audio_name)
{
    char why[160];
    const char *no = video_why_not(why, sizeof why);
    if (stop) return;
    if (no) {
        add_skip(r, "video", no);
        return;
    }
    char final[TB_PATH], made[TB_PATH], input[64];
    if (!tb_share_out_name(outdir, stem, o->from, o->to, "mp4", final, sizeof final) ||
        !bprintf(made, sizeof made, "%s/video.mp4", tmp)) {
        (void)bprintf(r->error, sizeof r->error, "the file name is too long");
        return;
    }
    (void)bprintf(input, sizeof input, "file:%s", audio_name);

    tb_transcript cut, none;
    tb_transcript_init(&none);
    none.seconds = length;
    if (tr && !cut_range(tr, o, length + o->from, &cut)) {
        (void)bprintf(r->error, sizeof r->error, "out of memory");
        return;
    }
    const tb_transcript *t = tr ? &cut : &none;
    tb_cues cues;
    errno = 0;
    bool built = tb_cues_build(&cues, t);
    bool soft = built && cues.n > 0; /* the mov_text track: only with something said */
    bool wrote = built && write_tmp(tmp, "subs.ass", &cues, t, stem, length, tb_sub_write_ass) &&
                 (!soft || write_tmp(tmp, "subs.srt", &cues, t, NULL, 0.0, NULL));
    if (built) tb_cues_free(&cues);
    if (tr) tb_transcript_free(&cut);
    tb_transcript_free(&none);
    if (!wrote) {
        (void)bprintf(r->error, sizeof r->error, "cannot write the subtitles for the video: %s",
                      strerror(errno ? errno : ENOMEM));
        return;
    }

    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    char threads[16], graph[1024];
    (void)bprintf(threads, sizeof threads, "%ld", cpus > 3 ? cpus / 2 : 1);
    /* the play head: the faint picture, with the played one let through left of x = W * t / length */
    double d = length > 0.01 ? length : 0.01;
    (void)bprintf(graph, sizeof graph,
                  "[0:v]format=gbrp,crop=1160:180:50:310[p];[1:v]format=gbrp,split[r][r2];"
                  "[r2]crop=1160:180:50:310[q];color=c=black:s=1160x180:r=5,format=gbrp[k];"
                  "color=c=white:s=1160x180:r=5,format=gbrp[wh];"
                  "[k][wh]overlay=x='W*t/%.3f-w':y=0:eval=frame:shortest=1[mask];[q][p][mask]maskedmerge[mm];"
                  "color=c=0xf0e8ff:s=2x180:r=5,format=gbrp[bar];"
                  "[mm][bar]overlay=x='W*t/%.3f-1':y=0:eval=frame:shortest=1[s];"
                  "[r][s]overlay=50:310,subtitles=subs.ass,format=yuv420p[v]",
                  d, d);
    char dur[32];
    (void)bprintf(dur, sizeof dur, "%.3f", d);
#define A(x) (char *)(uintptr_t)(x)
    char *const frame[] = {A("ffmpeg"), A("-nostdin"), A("-hide_banner"), A("-loglevel"), A("error"), A("-y"),
                           A("-threads"), threads, A("-filter_complex_threads"), threads, A("-i"), input,
                           A("-filter_complex"), A(frame_graph), A("-map"), A("[played]"), A("-frames:v"), A("1"),
                           A("file:frame.png"), A("-map"), A("[rest]"), A("-frames:v"), A("1"), A("file:rest.png"),
                           NULL};
    char *video[80];
    int n = 0;
    const char *head[] = {"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y", "-threads", threads,
                          "-filter_complex_threads", threads, "-loop", "1", "-framerate", "5", "-i",
                          "file:frame.png", "-loop", "1", "-framerate", "5", "-i", "file:rest.png", "-i", input};
    for (size_t i = 0; i < TB_LEN(head); i++) video[n++] = A(head[i]);
    if (soft) video[n++] = A("-i"), video[n++] = A("file:subs.srt");
    const char *mid[] = {"-filter_complex", graph, "-map", "[v]", "-map", "2:a"};
    for (size_t i = 0; i < TB_LEN(mid); i++) video[n++] = A(mid[i]);
    if (soft) video[n++] = A("-map"), video[n++] = A("3:s"), video[n++] = A("-c:s"), video[n++] = A("mov_text");
    const char *tail[] = {"-c:v", "libx264", "-tune", "stillimage", "-preset", "veryfast", "-crf", "28",
                          "-pix_fmt", "yuv420p", "-r", "5", "-c:a", "aac", "-b:a", "64k", "-t", dur,
                          "-map_metadata", "-1", "-movflags", "+faststart", "file:video.mp4"};
    /* the length is given with -t, not -shortest: the pictures loop for ever, and with a subtitle input
     * -shortest waits for that stream and never ends (ffmpeg 9) */
    for (size_t i = 0; i < TB_LEN(tail); i++) video[n++] = A(tail[i]);
    video[n] = NULL;
#undef A
    if (!run_ffmpeg(r, tmp, frame, TB_FF_LIMIT(d)) || !run_ffmpeg(r, tmp, video, TB_FF_LIMIT(d))) return;
    if (rename(made, final) != 0) {
        (void)bprintf(r->error, sizeof r->error, "cannot write %s.mp4: %s", stem, strerror(errno));
        return;
    }
    add_made(r, "video", final);
    char note[320];
    const char *base = strrchr(final, '/');
    tb_share_size_note(base ? base + 1 : final, r->made[r->nmade - 1].bytes, note, sizeof note);
    if (note[0]) add_note(r, note);
}

/* xdg-open on the page, not waited for: the desktop's browser lives on after this program ends */
static void open_page(const char *path, bool quiet)
{
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) return;
    posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    char *const argv[] = {(char *)(uintptr_t) "xdg-open", (char *)(uintptr_t)path, NULL};
    pid_t pid;
    int e = posix_spawnp(&pid, "xdg-open", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (e != 0 && !quiet) fprintf(stderr, "tapebox: cannot start xdg-open: %s\n", strerror(e));
}

/* TEXT for a terminal: control characters (an ESC in a file name would retitle or recolour it) become '?'. Only
 * when f is a terminal: a pipe gets the exact bytes. */
static void put_safe(FILE *f, const char *s)
{
    bool tty = isatty(fileno(f)) != 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        bool c1 = p[0] == 0xc2 && p[1] >= 0x80 && p[1] < 0xa0;
        if (tty && (*p < 0x20 || *p == 0x7f || c1)) {
            fputc('?', f);
            if (c1) p++;
        } else {
            fputc(*p, f);
        }
    }
}

static void finish(const tb_share_opts *o, const tb_share_report *r)
{
    if (o->json) {
        tb_share_report_json(r, stdout);
        return;
    }
    for (int i = 0; i < r->nmade; i++) {
        fputs("made ", stdout);
        put_safe(stdout, r->made[i].path);
        fputc('\n', stdout);
    }
    for (int i = 0; i < r->nskipped; i++) {
        printf("skipped %s: ", r->skipped[i].kind);
        put_safe(stdout, r->skipped[i].why);
        fputc('\n', stdout);
    }
    for (int i = 0; i < r->nnotes; i++) {
        fputs("note: ", stdout);
        put_safe(stdout, r->notes[i]);
        fputc('\n', stdout);
    }
    if (r->error[0]) {
        fputs("tapebox: ", stderr);
        put_safe(stderr, r->error);
        fputc('\n', stderr);
    }
}

int tb_share_main(int argc, char **argv)
{
    tb_share_opts o;
    char why[256];
    if (!tb_share_parse(argc, argv, &o, why, sizeof why)) {
        bool json = false;
        for (int i = 0; i < argc; i++) json = json || strcmp(argv[i], "--json") == 0;
        if (json) { /* whoever asked for JSON gets JSON, even for a wrong command line */
            tb_share_report bad;
            memset(&bad, 0, sizeof bad);
            tb_copy(bad.error, sizeof bad.error, why);
            tb_share_report_json(&bad, stdout);
        } else {
            fputs("tapebox: ", stderr);
            put_safe(stderr, why);
            fputc('\n', stderr);
        }
        return 1;
    }
    if (o.help) {
        printf("usage: %s\n", TB_SHARE_USAGE);
        return 0;
    }
    unsigned kinds = o.kinds ? o.kinds : TB_SHARE_HTML | TB_SHARE_VIDEO | TB_SHARE_SUBS;
    o.kinds = kinds;
    catch_signals();
    tb_share_report r;
    memset(&r, 0, sizeof r);
    char err[TB_PATH + 128];
    tb_file_info info;
    char abs[PATH_MAX];
    if (!tb_file_info_read(o.file, &info, err, sizeof err)) {
        (void)bprintf(r.error, sizeof r.error, "cannot read %s: %s", o.file, err);
        finish(&o, &r);
        return 1;
    }
    if (!realpath(o.file, abs)) {
        (void)bprintf(r.error, sizeof r.error, "cannot read %s: %s", o.file, strerror(errno));
        finish(&o, &r);
        return 1;
    }
    tb_copy(r.recording, sizeof r.recording, abs);
    if (o.from >= info.seconds) {
        char len[24];
        tb_clock(info.seconds, len, sizeof len);
        (void)bprintf(r.error, sizeof r.error, "the recording is only %s long", len);
        finish(&o, &r);
        return 1;
    }
    if (o.to > info.seconds) o.to = info.seconds; /* a --to past the end means the end */
    char dir[PATH_MAX], stem[256];
    const char *slash = strrchr(abs, '/');
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - abs), abs);
    if (dir[0] == '\0') tb_copy(dir, sizeof dir, "/");
    tb_copy(stem, sizeof stem, slash + 1);
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem) *dot = '\0';

    char outdir[PATH_MAX];
    if (o.out_dir) {
        if (!tb_mkdirs(o.out_dir, 0755) || !realpath(o.out_dir, outdir)) {
            (void)bprintf(r.error, sizeof r.error, "cannot create %s: %s", o.out_dir, strerror(errno));
            finish(&o, &r);
            return 1;
        }
    } else {
        tb_copy(outdir, sizeof outdir, dir);
    }

    tb_transcript tr;
    bool have = false;
    char tpath[TB_PATH];
    struct stat st;
    if (!bprintf(tpath, sizeof tpath, "%s/%s.transcript.json", dir, stem)) {
        (void)bprintf(r.error, sizeof r.error, "the recording's path is too long");
        finish(&o, &r);
        return 1;
    }
    if (stat(tpath, &st) == 0) {
        have = tb_transcript_read_json(&tr, tpath, err, sizeof err);
        if (!have) {
            /* the reader's message starts with the path: the note keeps the reason only */
            const char *reason = strncmp(err, tpath, strlen(tpath)) == 0 && err[strlen(tpath)] == ':' ? err + strlen(tpath) + 2 : err;
            char note[320];
            (void)bprintf(note, sizeof note, "cannot read the transcript: %s", reason);
            add_note(&r, note);
        }
    }
    r.transcript = have;

    char tmp[TB_PATH] = "";
    if ((kinds & (TB_SHARE_HTML | TB_SHARE_VIDEO)) || ((kinds & TB_SHARE_SUBS) && have)) {
        if (!bprintf(tmp, sizeof tmp, "%s/.tapebox-share-XXXXXX", outdir)) {
            (void)bprintf(r.error, sizeof r.error, "the output folder's path is too long");
            tmp[0] = '\0';
        } else if (!mkdtemp(tmp)) {
            (void)bprintf(r.error, sizeof r.error, "cannot write into %s: %s", outdir, strerror(errno));
            tmp[0] = '\0';
        }
    }
    char audio[TB_PATH];
    bool opus = false;
    bool encoded = !r.error[0] && (kinds & (TB_SHARE_HTML | TB_SHARE_VIDEO)) &&
                   encode_audio(&r, &o, tmp, &info, audio, sizeof audio, &opus);
    if (encoded && !stop && (kinds & TB_SHARE_HTML))
        make_html(&r, &o, tmp, outdir, stem, have ? &tr : NULL, &info, audio, opus);
    if (!r.error[0] && !stop && (kinds & TB_SHARE_SUBS))
        make_subtitles(&r, &o, tmp, outdir, stem, have ? &tr : NULL, info.seconds);
    if (encoded && !r.error[0] && !stop && (kinds & TB_SHARE_VIDEO)) {
        double end = o.to > 0.0 && o.to < info.seconds ? o.to : info.seconds;
        make_video(&r, &o, tmp, outdir, stem, have ? &tr : NULL, end - o.from, opus ? "audio.opus" : "audio.mp3");
    }
    tmp_clean(tmp, stem, &o);
    if (have) tb_transcript_free(&tr);
    if (stop) return 128 + stop; /* stopped: no report, nothing half-made left */

    const char *html = NULL;
    for (int i = 0; i < r.nmade; i++)
        if (strcmp(r.made[i].kind, "html") == 0) html = r.made[i].path;
    if (o.open && !html) add_note(&r, "nothing to open");
    finish(&o, &r);
    if (o.open && html) {
        fflush(stdout);
        open_page(html, o.json);
    }
    return tb_share_exit_code(&r);
}
