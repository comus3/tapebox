#include <math.h>
#include <signal.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "files.h"
#include "names.h"
#include "paths.h"
#include "writer.h"

static const char *taken_list[8];
static int ntaken;
static bool taken(const char *path, void *ud)
{
    (void)ud;
    for (int i = 0; i < ntaken; i++)
        if (strcmp(path, taken_list[i]) == 0) return true;
    return false;
}

static bool on_disk(const char *path, void *ud)
{
    struct stat st;
    (void)ud;
    return lstat(path, &st) == 0;
}

static void test_names(void)
{
    char out[200];
    tb_name_clean("  Call with Sam/Alex.  ", out, sizeof out);
    CHECK(strcmp(out, "Call with Sam-Alex") == 0);
    tb_name_clean("../../etc/passwd", out, sizeof out);
    CHECK(strcmp(out, "-..-etc-passwd") == 0 && strchr(out, '/') == NULL);
    tb_name_clean(".hidden\n\tname", out, sizeof out);
    CHECK(strcmp(out, "hiddenname") == 0);
    tb_name_clean("", out, sizeof out);
    CHECK(out[0] == '\0');
    tb_name_clean(NULL, out, sizeof out);
    CHECK(out[0] == '\0');
    char longname[400];
    memset(longname, 'a', sizeof longname - 1);
    longname[sizeof longname - 1] = '\0';
    tb_name_clean(longname, out, sizeof out);
    CHECK(strlen(out) == 120);
    /* a cut never splits a character: 119 'a' then a two-byte letter */
    memset(longname, 'a', 119);
    strcpy(longname + 119, "\xc3\xa9t\xc3\xa9");
    tb_name_clean(longname, out, sizeof out);
    CHECK(strlen(out) == 119);
    memset(longname, 'a', 118);
    strcpy(longname + 118, "\xc3\xa9t\xc3\xa9");
    tb_name_clean(longname, out, sizeof out);
    CHECK(strlen(out) == 120 && strcmp(out + 118, "\xc3\xa9") == 0);
    tb_name_clean("caf\xc3\xa9", out, sizeof out);
    CHECK(strcmp(out, "caf\xc3\xa9") == 0);

    struct tm when = {.tm_year = 126, .tm_mon = 11, .tm_mday = 7, .tm_hour = 22, .tm_min = 5, .tm_sec = 9};
    tb_file_plan plan;
    ntaken = 0;
    CHECK(tb_name_plan("/rec", "", &when, TB_FMT_FLAC, false, taken, NULL, &plan));
    CHECK(strcmp(plan.path, "/rec/Recording 2026-12-07 22.05.09.flac") == 0 && plan.stem[0][0] == '\0' && plan.format == TB_FMT_FLAC);
    CHECK(tb_name_plan("/rec", "Mum", &when, TB_FMT_MP3, true, taken, NULL, &plan));
    CHECK(strcmp(plan.path, "/rec/Mum.mp3") == 0 && strcmp(plan.stem[TB_CH_MIC], "/rec/Mum (Microphone).mp3") == 0);
    CHECK(strcmp(plan.stem[TB_CH_CALL], "/rec/Mum (Call).mp3") == 0 && strcmp(plan.stem[TB_CH_OTHER], "/rec/Mum (Other sounds).mp3") == 0);
    /* a taken name moves on; so does a name whose channel file is taken */
    taken_list[ntaken++] = "/rec/Mum.mp3";
    taken_list[ntaken++] = "/rec/Mum (2) (Call).mp3";
    CHECK(tb_name_plan("/rec", "Mum", &when, TB_FMT_MP3, true, taken, NULL, &plan) && strcmp(plan.path, "/rec/Mum (3).mp3") == 0);
    CHECK(tb_name_plan("/rec", "Mum", &when, TB_FMT_MP3, false, taken, NULL, &plan) && strcmp(plan.path, "/rec/Mum (2).mp3") == 0);
    CHECK(tb_name_plan("/rec", "Mum", &when, TB_FMT_WAV, false, NULL, NULL, &plan) && strcmp(plan.path, "/rec/Mum.wav") == 0);
    char deep[TB_PATH + 100];
    memset(deep, 'd', sizeof deep - 1);
    deep[0] = '/';
    deep[sizeof deep - 1] = '\0';
    CHECK(!tb_name_plan(deep, "x", &when, TB_FMT_FLAC, false, taken, NULL, &plan)); /* does not fit: refused */
}

/* 1.5 s of two tones through the writer as the real-time side would: in blocks, with some silence asked for */
static uint64_t record(tb_writer *w, const tb_file_plan *plan, bool with_stems)
{
    char err[TB_PATH + 128] = "";
    CHECK(tb_writer_start(w, plan, err, sizeof err));
    CHECK(err[0] == '\0' && tb_writer_running(w));
    static float mix[256 * 2], stem[256 * 2];
    float *stems[TB_NCH] = {stem, NULL, stem};
    uint64_t frames = 0;
    for (int block = 0; block < 281; block++) {
        for (int i = 0; i < 256; i++) {
            double t = (double)(block * 256 + i) / 48000.0;
            mix[2 * i] = (float)(0.5 * sin(2.0 * M_PI * 440.0 * t));
            mix[2 * i + 1] = (float)(0.25 * sin(2.0 * M_PI * 1000.0 * t));
            stem[2 * i] = stem[2 * i + 1] = 0.125f;
        }
        tb_writer_push(w, mix, with_stems ? stems : NULL, 256);
        frames += 256;
        if (block % 64 == 0) usleep(2000);
    }
    tb_writer_push(w, NULL, NULL, 4800); /* a tenth of a second that never came */
    frames += 4800;
    CHECK(tb_writer_pushed(w) == frames && tb_writer_dropped(w) == 0);
    tb_writer_stop(w);
    CHECK(!tb_writer_running(w));
    tb_writer_error(w, err, sizeof err);
    CHECK(err[0] == '\0');
    return frames;
}

/* a WAV of `seconds` at `rate`: a 440 Hz sine at 0.5 on the left, silence on the right */
static bool write_wav(const char *path, int rate, double seconds)
{
    SF_INFO si = {.samplerate = rate, .channels = 2, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_16};
    SNDFILE *sf = sf_open(path, SFM_WRITE, &si);
    if (!sf) return false;
    sf_count_t frames = (sf_count_t)(seconds * rate);
    float buf[2];
    bool ok = true;
    for (sf_count_t i = 0; i < frames && ok; i++) {
        buf[0] = (float)(0.5 * sin(2.0 * M_PI * 440.0 * (double)i / rate));
        buf[1] = 0.0f;
        ok = sf_writef_float(sf, buf, 1) == 1;
    }
    return sf_close(sf) == 0 && ok;
}

/* a part of a file, mixed down to one channel: what `tapebox share` embeds in its page */
static void test_encode_part(const char *dir)
{
    char wav[TB_PATH], to[TB_PATH], err[TB_PATH + 128] = "";
    tb_file_info info;
    snprintf(wav, sizeof wav, "%s/part-src.wav", dir);
    CHECK(write_wav(wav, 48000, 3.0));
    if (tb_format_supported(TB_FMT_OPUS, 48000)) {
        snprintf(to, sizeof to, "%s/x.opus", dir);
        CHECK(tb_file_encode_part(wav, to, 1.0, 2.5, true, NULL, err, sizeof err));
        CHECK(tb_file_info_read(to, &info, err, sizeof err) && info.channels == 1 && fabs(info.seconds - 1.5) < 0.03);
        static float peaks[10];
        CHECK(tb_file_peaks(to, 10, peaks, &info, err, sizeof err) && fabsf(peaks[5] - 0.25f) < 0.05f); /* the mean of both sides */
        /* to the end, both channels kept */
        CHECK(tb_file_encode_part(wav, to, 2.0, 0.0, false, NULL, err, sizeof err));
        CHECK(tb_file_info_read(to, &info, err, sizeof err) && info.channels == 2 && fabs(info.seconds - 1.0) < 0.03);
    } else {
        printf("test_files: opus cannot be written by this libsndfile: part to opus skipped\n");
    }
    snprintf(wav, sizeof wav, "%s/part-44.wav", dir);
    CHECK(write_wav(wav, 44100, 2.0));
    if (tb_format_supported(TB_FMT_MP3, 44100)) {
        snprintf(to, sizeof to, "%s/x.mp3", dir);
        CHECK(tb_file_encode_part(wav, to, 0.5, 1.5, true, NULL, err, sizeof err));
        CHECK(tb_file_info_read(to, &info, err, sizeof err) && info.channels == 1 && info.rate == 44100);
        CHECK(fabs(info.seconds - 1.0) < 0.08);
    }
    /* Opus takes only its own rates: said before anything is opened (sf_format_check takes any rate) */
    SF_INFO probe;
    CHECK(!tb_sf_info(TB_FMT_OPUS, 44100, 1, &probe) && !tb_format_supported(TB_FMT_OPUS, 44100));
    /* ... so a voice at such a rate is resampled to 48 kHz: 44.1 and 96 kHz down, 7000 Hz up; the tone keeps
     * its level and the length stays */
    static const int rates[] = {44100, 96000, 7000};
    for (size_t i = 0; i < sizeof rates / sizeof rates[0] && tb_format_supported(TB_FMT_OPUS, 48000); i++) {
        snprintf(wav, sizeof wav, "%s/part-r%d.wav", dir, rates[i]);
        CHECK(write_wav(wav, rates[i], 2.0));
        snprintf(to, sizeof to, "%s/r%d.opus", dir, rates[i]);
        CHECK(tb_file_encode_part(wav, to, 0.0, 0.0, true, NULL, err, sizeof err));
        CHECK(tb_file_info_read(to, &info, err, sizeof err) && info.channels == 1 && info.rate == 48000);
        CHECK(fabs(info.seconds - 2.0) < 0.05);
        static float rp[10];
        CHECK(tb_file_peaks(to, 10, rp, &info, err, sizeof err) && fabsf(rp[5] - 0.25f) < 0.06f);
        /* and a part of it */
        CHECK(tb_file_encode_part(wav, to, 0.5, 1.5, true, NULL, err, sizeof err));
        CHECK(tb_file_info_read(to, &info, err, sizeof err) && fabs(info.seconds - 1.0) < 0.05);
    }
    /* stereo kept at a rate Opus refuses cannot be resampled here: refused, nothing left */
    snprintf(wav, sizeof wav, "%s/part-44.wav", dir);
    snprintf(to, sizeof to, "%s/x44.opus", dir);
    CHECK(!tb_file_encode_part(wav, to, 0.0, 0.0, false, NULL, err, sizeof err) && access(to, F_OK) != 0);
    /* asked to stop before it starts: refused, nothing left */
    volatile sig_atomic_t stop = 1;
    snprintf(to, sizeof to, "%s/stopped.flac", dir);
    CHECK(!tb_file_encode_part(wav, to, 0.0, 0.0, true, &stop, err, sizeof err) && access(to, F_OK) != 0);
    snprintf(to, sizeof to, "%s/bad.txt", dir);
    CHECK(!tb_file_encode_part(wav, to, 0.0, 0.0, true, NULL, err, sizeof err) && access(to, F_OK) != 0);
}

static void touch(const char *path, time_t age)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    if (f) fclose(f);
    struct timeval tv[2];
    tv[0].tv_sec = tv[1].tv_sec = time(NULL) - age;
    tv[0].tv_usec = tv[1].tv_usec = 0;
    CHECK(utimes(path, tv) == 0);
}

/* /tmp/tapebox-UID, used without XDG_RUNTIME_DIR: only a real directory of ours will do */
static void test_private_dir(void)
{
    char base[] = "/tmp/tapebox-test-private-XXXXXX", dir[TB_PATH], link[TB_PATH];
    CHECK(mkdtemp(base) != NULL);
    snprintf(dir, sizeof dir, "%s/dir", base);
    snprintf(link, sizeof link, "%s/link", base);
    CHECK(mkdir(dir, 0700) == 0 && chmod(dir, 0777) == 0 && symlink(dir, link) == 0);
    CHECK(!tb_dir_is_private(link));
    CHECK(tb_dir_is_private(dir));
    struct stat st;
    CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(!tb_dir_is_private("/nonexistent/tapebox"));
    CHECK(getuid() == 0 || !tb_dir_is_private("/")); /* somebody else's */
    CHECK(unlink(link) == 0 && rmdir(dir) == 0 && rmdir(base) == 0);
}

static void test_live_paths(void)
{
    char *old_cache = getenv("XDG_CACHE_HOME") ? strdup(getenv("XDG_CACHE_HOME")) : NULL;
    char *old_home = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    tb_live_files f;
    setenv("XDG_CACHE_HOME", "/tmp/c", 1);
    CHECK(tb_live_files_for("/x/Rec 1.flac", &f));
    CHECK(strcmp(f.mic, "/tmp/c/tapebox/live/Rec 1.mic.raw") == 0);
    CHECK(strcmp(f.them, "/tmp/c/tapebox/live/Rec 1.them.raw") == 0);
    CHECK(strcmp(f.done, "/tmp/c/tapebox/live/Rec 1.done") == 0);
    CHECK(strcmp(f.stopped, "/tmp/c/tapebox/live/Rec 1.stopped") == 0);
    CHECK(strcmp(f.json, "/tmp/c/tapebox/live/Rec 1.transcript.live.json") == 0);
    CHECK(tb_live_files_for("Take.part.wav", &f) && strcmp(f.mic, "/tmp/c/tapebox/live/Take.part.mic.raw") == 0);
    CHECK(!tb_live_files_for("/x/", &f) && !tb_live_files_for(NULL, &f));
    unsetenv("XDG_CACHE_HOME");
    setenv("HOME", "/h", 1);
    char dir[TB_PATH];
    CHECK(tb_live_dir(dir, sizeof dir, false) && strcmp(dir, "/h/.cache/tapebox/live") == 0);

    /* the sweep: what a crash left more than a day ago goes, the rest stays */
    char cache[] = "/tmp/tapebox-test-cache-XXXXXX";
    CHECK(mkdtemp(cache) != NULL);
    setenv("XDG_CACHE_HOME", cache, 1);
    CHECK(tb_live_sweep(86400) == 0); /* no folder yet */
    CHECK(tb_live_dir(dir, sizeof dir, true));
    struct stat st;
    CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);
    char stale[TB_PATH + 32], fresh[TB_PATH + 32];
    snprintf(stale, sizeof stale, "%s/old.mic.raw", dir);
    snprintf(fresh, sizeof fresh, "%s/new.mic.raw", dir);
    touch(stale, 2 * 86400);
    touch(fresh, 0);
    char stale_part[TB_PATH + 48];
    snprintf(stale_part, sizeof stale_part, "%s/old.transcript.live.json.part", dir); /* text of a call */
    touch(stale_part, 2 * 86400);
    /* not the sweep's: an old file of another name, an old folder, an old link to a file outside */
    char other[TB_PATH + 32], sub[TB_PATH + 32], link_[TB_PATH + 32], outside[TB_PATH + 32];
    snprintf(other, sizeof other, "%s/notes.txt", dir);
    snprintf(sub, sizeof sub, "%s/old.done", dir);
    snprintf(link_, sizeof link_, "%s/link.mic.raw", dir);
    snprintf(outside, sizeof outside, "%s/outside.mic.raw", cache);
    touch(other, 2 * 86400);
    CHECK(mkdir(sub, 0700) == 0);
    touch(outside, 2 * 86400);
    CHECK(symlink(outside, link_) == 0);
    struct timeval aged[2] = {{time(NULL) - 2 * 86400, 0}, {time(NULL) - 2 * 86400, 0}};
    CHECK(utimes(sub, aged) == 0 && lutimes(link_, aged) == 0);
    CHECK(tb_live_sweep(86400) == 2);
    CHECK(access(stale, F_OK) != 0 && access(stale_part, F_OK) != 0 && access(fresh, F_OK) == 0);
    CHECK(access(other, F_OK) == 0 && access(sub, F_OK) == 0 && access(outside, F_OK) == 0);
    CHECK(tb_live_files_for("/rec/new.flac", &f));
    touch(f.done, 0);
    char part[TB_PATH + 8];
    snprintf(part, sizeof part, "%s.part", f.done);
    touch(part, 0);
    char json_part[TB_PATH + 8];
    snprintf(json_part, sizeof json_part, "%s.part", f.json);
    touch(json_part, 0);
    tb_live_remove(&f); /* three of the five are not there */
    CHECK(access(fresh, F_OK) != 0 && access(f.done, F_OK) != 0 && access(part, F_OK) != 0 && access(json_part, F_OK) != 0);
    char cmd[TB_PATH + 64];
    snprintf(cmd, sizeof cmd, "rm -rf -- '%s'", cache);
    CHECK(strncmp(cache, "/tmp/tapebox-test-cache-", 24) == 0 && system(cmd) == 0);

    if (old_cache) setenv("XDG_CACHE_HOME", old_cache, 1); else unsetenv("XDG_CACHE_HOME");
    if (old_home) setenv("HOME", old_home, 1); else unsetenv("HOME");
    free(old_cache);
    free(old_home);
}

static long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static int raw_peak(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    int peak = 0, lo, hi;
    while ((lo = fgetc(f)) != EOF && (hi = fgetc(f)) != EOF) {
        int v = (int16_t)(uint16_t)((unsigned)lo | ((unsigned)hi << 8));
        if (abs(v) > peak) peak = abs(v);
    }
    fclose(f);
    return peak;
}

/* 1 s at 48 kHz through the writer with the tap on: the copies are 16 kHz, mono, at the faders' levels */
static void test_tap(tb_writer *w, const char *dir)
{
    tb_file_plan plan;
    memset(&plan, 0, sizeof plan);
    plan.format = TB_FMT_FLAC;
    plan.rate = 48000;
    snprintf(plan.path, sizeof plan.path, "%s/tapped.flac", dir);
    char mic[TB_PATH + 32], them[TB_PATH + 32], err[TB_PATH + 128] = "";
    snprintf(mic, sizeof mic, "%s/tapped.mic.raw", dir);
    snprintf(them, sizeof them, "%s/tapped.them.raw", dir);
    tb_writer_set_tap(w, mic, them);
    CHECK(tb_writer_start(w, &plan, err, sizeof err) && tb_writer_tapping(w));
    static float mix[256 * 2], s_mic[256 * 2], s_call[256 * 2], s_other[256 * 2];
    float *stems[TB_NCH] = {s_mic, s_call, s_other};
    const float gain[TB_NCH] = {1.0f, 0.5f, 1.0f};
    for (uint32_t at = 0; at < 48000; at += 256) {
        uint32_t n = 48000 - at < 256 ? 48000 - at : 256;
        for (uint32_t i = 0; i < n; i++) {
            float v = (float)sin(2.0 * M_PI * 440.0 * (double)(at + i) / 48000.0);
            s_mic[2 * i] = s_mic[2 * i + 1] = 0.5f * v;
            s_call[2 * i] = s_call[2 * i + 1] = 0.25f * v;
            s_other[2 * i] = s_other[2 * i + 1] = 0.25f * v;
            mix[2 * i] = mix[2 * i + 1] = 0.5f * v;
        }
        tb_writer_push(w, mix, stems, n);
        tb_writer_push_tap(w, stems, gain, n);
    }
    CHECK(tb_writer_tap_dropped(w) == 0);
    tb_writer_stop(w);
    CHECK(!tb_writer_tapping(w));
    long size = file_size(mic);
    CHECK(size >= 32000 - 64 && size <= 32000 + 64);
    CHECK(file_size(them) == size);
    int pm = raw_peak(mic), pt = raw_peak(them);
    CHECK(fabs(pm - 0.5 * 32767) <= 0.03 * 0.5 * 32767);
    CHECK(fabs(pt - 0.375 * 32767) <= 0.03 * 0.375 * 32767);
    struct stat st;
    CHECK(stat(mic, &st) == 0 && (st.st_mode & 0777) == 0600);
    /* the next recording has no tap unless it is asked again */
    snprintf(plan.path, sizeof plan.path, "%s/untapped.flac", dir);
    CHECK(tb_writer_start(w, &plan, err, sizeof err) && !tb_writer_tapping(w));
    tb_writer_push_tap(w, stems, gain, 256); /* not tapping: nothing happens */
    tb_writer_stop(w);
    CHECK(file_size(mic) == size);
}

/* tap files that cannot be made: the recording does not care */
static void test_tap_failure(tb_writer *w, const char *dir)
{
    tb_file_plan plan;
    memset(&plan, 0, sizeof plan);
    plan.format = TB_FMT_FLAC;
    plan.rate = 48000;
    snprintf(plan.path, sizeof plan.path, "%s/untouched.flac", dir);
    char mic[TB_PATH + 64], them[TB_PATH + 64], err[TB_PATH + 128] = "";
    snprintf(mic, sizeof mic, "%s/no-such-folder/x.mic.raw", dir);
    snprintf(them, sizeof them, "%s/no-such-folder/x.them.raw", dir);
    tb_writer_set_tap(w, mic, them);
    CHECK(tb_writer_start(w, &plan, err, sizeof err) && err[0] == '\0');
    CHECK(tb_writer_running(w) && !tb_writer_tapping(w));
    static float mix[480 * 2];
    float *stems[TB_NCH] = {mix, mix, mix};
    const float gain[TB_NCH] = {1.0f, 1.0f, 1.0f};
    for (int i = 0; i < 100; i++) {
        tb_writer_push(w, mix, stems, 480);
        tb_writer_push_tap(w, stems, gain, 480);
    }
    tb_writer_stop(w);
    tb_writer_error(w, err, sizeof err);
    CHECK(err[0] == '\0');
    tb_file_info info;
    CHECK(tb_file_info_read(plan.path, &info, err, sizeof err) && fabs(info.seconds - 1.0) < 0.0001);
}

int main(void)
{
    test_private_dir();
    test_live_paths();
    test_names();

    char dir[] = "/tmp/tapebox-test-files-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    tb_writer *w = tb_writer_new();
    CHECK(w != NULL);
    if (!w) return check_result("test_files");
    CHECK(tb_format_supported(TB_FMT_FLAC, 48000) && tb_format_supported(TB_FMT_WAV, 44100));
    CHECK(!tb_format_supported(TB_FMT_COUNT, 48000));
    CHECK(tb_writer_fail_fd(w) >= 0 && !tb_writer_running(w) && !tb_writer_has_stem(w, 0));
    tb_writer_push(w, NULL, NULL, 100); /* not recording: nothing happens */
    CHECK(tb_writer_pushed(w) == 0);
    tb_writer_stop(w); /* nor here */

    struct tm when = {.tm_year = 126, .tm_mon = 0, .tm_mday = 1};
    char err[TB_PATH + 128];
    for (int f = 0; f < TB_FMT_COUNT; f++) {
        if (!tb_format_supported((enum tb_format)f, 48000)) {
            printf("test_files: %s cannot be written by this libsndfile: skipped\n", tb_format_name((enum tb_format)f));
            continue;
        }
        bool lossless = f == TB_FMT_FLAC || f == TB_FMT_WAV;
        tb_file_plan plan;
        CHECK(tb_name_plan(dir, "take", &when, (enum tb_format)f, f == TB_FMT_FLAC, on_disk, NULL, &plan));
        plan.rate = 48000;
        uint64_t frames = record(w, &plan, f == TB_FMT_FLAC);
        tb_file_info info;
        CHECK(tb_file_info_read(plan.path, &info, err, sizeof err));
        CHECK(info.rate == 48000 && info.channels == 2);
        double want = (double)frames / 48000.0;
        CHECK(fabs(info.seconds - want) < (lossless ? 0.0001 : 0.08));
        static float peaks[200];
        CHECK(tb_file_peaks(plan.path, 200, peaks, &info, err, sizeof err));
        CHECK(fabsf(peaks[50] - 0.5f) < (lossless ? 0.002f : 0.06f)); /* the louder side */
        CHECK(peaks[199] < (lossless ? 0.0001f : 0.02f));             /* the silence at the end */
        if (f == TB_FMT_FLAC) { /* the channel files: as long as the mix, silence where no channel was given */
            tb_file_info si;
            CHECK(tb_file_info_read(plan.stem[TB_CH_MIC], &si, err, sizeof err) && fabs(si.seconds - want) < 0.0001);
            CHECK(tb_file_peaks(plan.stem[TB_CH_MIC], 10, peaks, &si, err, sizeof err) && fabsf(peaks[3] - 0.125f) < 0.001f);
            CHECK(tb_file_peaks(plan.stem[TB_CH_CALL], 10, peaks, &si, err, sizeof err) && peaks[3] == 0.0f);
            CHECK(fabs(si.seconds - want) < 0.0001);
            /* a copy in every other format */
            for (int t = 0; t < TB_FMT_COUNT; t++) {
                char to[TB_PATH + 32];
                if (!tb_format_supported((enum tb_format)t, 48000)) continue;
                snprintf(to, sizeof to, "%s/copy.%s", dir, tb_format_name((enum tb_format)t));
                CHECK(tb_file_convert(plan.path, to, err, sizeof err));
                CHECK(tb_file_info_read(to, &si, err, sizeof err) && fabs(si.seconds - want) < 0.08 && si.channels == 2);
                CHECK(!tb_file_convert(plan.path, to, err, sizeof err) && strstr(err, "already there")); /* never over a file */
            }
        }
    }
    /* refusals */
    tb_file_info info;
    static float peaks[4];
    char path[TB_PATH + 64];
    snprintf(path, sizeof path, "%s/absent.flac", dir);
    CHECK(!tb_file_info_read(path, &info, err, sizeof err) && strstr(err, "cannot read"));
    CHECK(!tb_file_peaks(path, 4, peaks, &info, err, sizeof err));
    snprintf(path, sizeof path, "%s/take.flac", dir);
    CHECK(!tb_file_peaks(path, 0, peaks, &info, err, sizeof err));
    char bad[TB_PATH + 64];
    snprintf(bad, sizeof bad, "%s/copy.txt", dir);
    CHECK(!tb_file_convert(path, bad, err, sizeof err) && strstr(err, "must end in"));
    /* a file that cannot be made: said at the start, nothing left behind, the writer still usable */
    tb_file_plan plan;
    memset(&plan, 0, sizeof plan);
    plan.format = TB_FMT_FLAC;
    plan.rate = 48000;
    snprintf(plan.path, sizeof plan.path, "%s/no-such-folder/x.flac", dir);
    CHECK(!tb_writer_start(w, &plan, err, sizeof err) && strstr(err, "cannot make") && !tb_writer_running(w));
    snprintf(plan.path, sizeof plan.path, "%s/ok.flac", dir);
    snprintf(plan.stem[TB_CH_CALL], sizeof plan.stem[0], "%s/no-such-folder/x (Call).flac", dir);
    CHECK(!tb_writer_start(w, &plan, err, sizeof err));
    CHECK(access(plan.path, F_OK) != 0); /* the mix that was opened first is not left as an empty file */
    plan.stem[TB_CH_CALL][0] = '\0';
    plan.rate = 0; /* no format takes this */
    err[0] = '\0';
    CHECK(!tb_writer_start(w, &plan, err, sizeof err) && err[0] != '\0' && !tb_writer_running(w));
    CHECK(access(plan.path, F_OK) != 0);
    plan.rate = 48000;
    CHECK(tb_writer_start(w, &plan, err, sizeof err) && !tb_writer_start(w, &plan, err, sizeof err)); /* one at a time */
    /* a disk that does not follow: the block is dropped whole and counted, the files stay the same length */
    uint64_t total = 0;
    for (int i = 0; i < 4000; i++) { /* far more than the queue holds, faster than anything writes */
        tb_writer_push(w, NULL, NULL, 8192);
        total += 8192;
    }
    CHECK(tb_writer_pushed(w) + tb_writer_dropped(w) == total);
    tb_writer_stop(w);
    CHECK(tb_file_info_read(plan.path, &info, err, sizeof err));
    CHECK(fabs(info.seconds - (double)tb_writer_pushed(w) / 48000.0) < 0.001);
    test_tap(w, dir);
    test_tap_failure(w, dir);
    tb_writer_free(w);
    test_encode_part(dir);

    char cmd[TB_PATH + 64];
    snprintf(cmd, sizeof cmd, "rm -rf -- '%s'", dir);
    CHECK(strncmp(dir, "/tmp/tapebox-test-files-", 24) == 0 && system(cmd) == 0);
    return check_result("test_files");
}
