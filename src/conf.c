#include "conf.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "util.h"

static const char *const CH_NAME[TB_NCH] = {"mic", "call", "other"};
static const char *const CH_TITLE[TB_NCH] = {"Microphone", "Call", "Other sounds"};
static const char *const FMT_NAME[TB_FMT_COUNT] = {"flac", "wav", "opus", "mp3"};

const char *tb_channel_name(int ch)
{
    return ch >= 0 && ch < TB_NCH ? CH_NAME[ch] : "?";
}

const char *tb_channel_title(int ch)
{
    return ch >= 0 && ch < TB_NCH ? CH_TITLE[ch] : "?";
}

int tb_channel_from(const char *name)
{
    for (int i = 0; i < TB_NCH; i++)
        if (tb_streq(name, CH_NAME[i])) return i;
    return -1;
}

const char *tb_format_name(enum tb_format f)
{
    return (int)f >= 0 && f < TB_FMT_COUNT ? FMT_NAME[f] : "?";
}

bool tb_format_from(const char *name, enum tb_format *out)
{
    for (int i = 0; i < TB_FMT_COUNT; i++) {
        if (tb_strcaseeq(name, FMT_NAME[i])) {
            *out = (enum tb_format)i;
            return true;
        }
    }
    if (tb_strcaseeq(name, "ogg")) {
        *out = TB_FMT_OPUS;
        return true;
    }
    return false;
}

bool tb_format_of_path(const char *path, enum tb_format *out)
{
    const char *dot = path ? strrchr(path, '.') : NULL;
    if (!dot || strchr(dot, '/')) return false;
    return tb_format_from(dot + 1, out);
}

void tb_settings_defaults(tb_settings *s, const char *home, const char *dir, const char *ignore)
{
    memset(s, 0, sizeof *s);
    s->mute[TB_CH_OTHER] = true; /* a call recorder: music and games stay out until asked for */
    s->limiter = true;
    s->call_auto = true;
    s->format = TB_FMT_FLAC;
    tb_copy(s->mic_source, sizeof s->mic_source, "default");
    if (dir && *dir)
        tb_copy(s->folder, sizeof s->folder, dir);
    else
        snprintf(s->folder, sizeof s->folder, "%s/Music/Tapebox", home && *home ? home : ".");
    tb_copy(s->ignore, sizeof s->ignore, ignore ? ignore : "");
    s->transcribe = false;
    tb_copy(s->language, sizeof s->language, "auto");
}

static bool parse_bool(const char *v, bool current, bool *out)
{
    static const char *const yes[] = {"1", "on", "true", "yes"};
    static const char *const no[] = {"0", "off", "false", "no"};
    for (size_t i = 0; i < TB_LEN(yes); i++) {
        if (tb_strcaseeq(v, yes[i])) {
            *out = true;
            return true;
        }
        if (tb_strcaseeq(v, no[i])) {
            *out = false;
            return true;
        }
    }
    if (tb_strcaseeq(v, "toggle")) {
        *out = !current;
        return true;
    }
    return false;
}

static bool parse_db(const char *v, float *out)
{
    if (tb_strcaseeq(v, "off") || tb_strcaseeq(v, "-inf")) {
        *out = TB_VOL_MIN;
        return true;
    }
    char *end = NULL;
    errno = 0;
    double d = strtod(v, &end);
    if (errno || end == v || *end != '\0' || !isfinite(d)) return false;
    if (d < (double)TB_VOL_MIN) d = (double)TB_VOL_MIN;
    if (d > (double)TB_VOL_MAX) d = (double)TB_VOL_MAX;
    *out = (float)d;
    return true;
}

/* a name that goes in a one-line file and a comma list: printable, no line break */
static bool plain_text(const char *v)
{
    for (const unsigned char *p = (const unsigned char *)v; *p; p++)
        if (*p < 0x20 || *p == 0x7f) return false;
    return true;
}

const char *tb_settings_set(tb_settings *s, const char *key, const char *value)
{
    if (!key || !value) return "a setting needs a name and a value";
    if (!plain_text(value)) return "the value has control characters";
    if (tb_streq(key, "transcribe.language")) {
        /* auto, or two or three small letters: the transcriber knows which ones are languages */
        size_t n = strlen(value);
        bool code = n >= 2 && n <= 3;
        for (size_t i = 0; i < n && code; i++) code = value[i] >= 'a' && value[i] <= 'z';
        if (!tb_streq(value, "auto") && !code) return "the language is auto or a code such as fr or en";
        return tb_copy(s->language, sizeof s->language, value) ? NULL : "the language is auto or a code such as fr or en";
    }
    const char *dot = strchr(key, '.');
    if (dot) {
        char head[16];
        size_t n = (size_t)(dot - key);
        if (n >= sizeof head) return "unknown setting";
        memcpy(head, key, n);
        head[n] = '\0';
        const char *what = dot + 1;
        int ch = tb_channel_from(head);
        if (tb_streq(head, "master") && tb_streq(what, "volume"))
            return parse_db(value, &s->master_db) ? NULL : "a volume is a number of decibels (-60 to 12) or off";
        if (ch < 0) return "unknown setting";
        if (tb_streq(what, "volume"))
            return parse_db(value, &s->volume_db[ch]) ? NULL : "a volume is a number of decibels (-60 to 12) or off";
        if (tb_streq(what, "mute"))
            return parse_bool(value, s->mute[ch], &s->mute[ch]) ? NULL : "mute takes on, off or toggle";
        if (ch == TB_CH_MIC && tb_streq(what, "source")) {
            if (!*value) return "the microphone is default, none or a device name";
            return tb_copy(s->mic_source, sizeof s->mic_source, value) ? NULL : "that device name is too long";
        }
        if (ch == TB_CH_CALL && tb_streq(what, "auto"))
            return parse_bool(value, s->call_auto, &s->call_auto) ? NULL : "call.auto takes on, off or toggle";
        if (ch == TB_CH_CALL && tb_streq(what, "apps"))
            return tb_copy(s->call_apps, sizeof s->call_apps, value) ? NULL : "that list is too long";
        return "unknown setting";
    }
    if (tb_streq(key, "limiter"))
        return parse_bool(value, s->limiter, &s->limiter) ? NULL : "limiter takes on, off or toggle";
    if (tb_streq(key, "stems"))
        return parse_bool(value, s->stems, &s->stems) ? NULL : "stems takes on, off or toggle";
    if (tb_streq(key, "format"))
        return tb_format_from(value, &s->format) ? NULL : "the format is flac, wav, opus or mp3";
    if (tb_streq(key, "folder")) {
        if (value[0] != '/') return "the folder is a full path";
        return tb_copy(s->folder, sizeof s->folder, value) ? NULL : "that path is too long";
    }
    if (tb_streq(key, "ignore"))
        return tb_copy(s->ignore, sizeof s->ignore, value) ? NULL : "that list is too long";
    if (tb_streq(key, "transcribe"))
        return parse_bool(value, s->transcribe, &s->transcribe) ? NULL : "transcribe takes on, off or toggle";
    return "unknown setting";
}

bool tb_settings_load(tb_settings *s, const char *path)
{
    FILE *f = fopen(path, "re");
    if (!f) return errno == ENOENT;
    char line[1200];
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (line[0] == '#' || line[0] == '\0') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        (void)tb_settings_set(s, line, eq + 1);
    }
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

bool tb_settings_save(const tb_settings *s, const char *path)
{
    char tmp[TB_PATH];
    if (snprintf(tmp, sizeof tmp, "%s.tmp.%ld", path, (long)getpid()) >= (int)sizeof tmp) return false;
    FILE *f = fopen(tmp, "we");
    if (!f) return false;
    fprintf(f, "# tapebox settings (written by the program; edit while it is not running)\n");
    for (int ch = 0; ch < TB_NCH; ch++) {
        fprintf(f, "%s.volume=%.1f\n", CH_NAME[ch], (double)s->volume_db[ch]);
        fprintf(f, "%s.mute=%d\n", CH_NAME[ch], s->mute[ch] ? 1 : 0);
    }
    fprintf(f, "mic.source=%s\n", s->mic_source);
    fprintf(f, "call.auto=%d\n", s->call_auto ? 1 : 0);
    fprintf(f, "call.apps=%s\n", s->call_apps);
    fprintf(f, "master.volume=%.1f\n", (double)s->master_db);
    fprintf(f, "limiter=%d\n", s->limiter ? 1 : 0);
    fprintf(f, "format=%s\n", tb_format_name(s->format));
    fprintf(f, "stems=%d\n", s->stems ? 1 : 0);
    fprintf(f, "folder=%s\n", s->folder);
    fprintf(f, "ignore=%s\n", s->ignore);
    fprintf(f, "transcribe=%d\n", s->transcribe ? 1 : 0);
    fprintf(f, "transcribe.language=%s\n", s->language);
    bool ok = !ferror(f);
    if (fclose(f) != 0) ok = false;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}
