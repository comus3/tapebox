#include "transcript.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jread.h"
#include "util.h"

#define PARAGRAPH_GAP 2.0   /* a silence longer than this starts a new paragraph */
#define PARAGRAPH_BYTES 600
#define ECHO_MARGIN 1.5     /* seconds around a line in which its echo is looked for */
#define ECHO_SHARE 0.7
#define ECHO_MIN_WORDS 3
#define MAX_WORDS 4096
#define MAX_FILE (256u << 20)

void tb_transcript_init(tb_transcript *t)
{
    memset(t, 0, sizeof *t);
}

void tb_transcript_free(tb_transcript *t)
{
    for (int i = 0; i < t->nspeakers; i++) free(t->speakers[i].voice);
    for (size_t i = 0; i < t->nlines; i++) free(t->lines[i].text);
    free(t->lines);
    memset(t, 0, sizeof *t);
}

int tb_transcript_speaker(tb_transcript *t, const char *id, const char *name, const char *source)
{
    for (int i = 0; i < t->nspeakers; i++)
        if (tb_streq(t->speakers[i].id, id)) return i;
    if (t->nspeakers >= TB_SPEAKER_MAX) return -1;
    tb_speaker *s = &t->speakers[t->nspeakers];
    memset(s, 0, sizeof *s);
    tb_copy(s->id, sizeof s->id, id);
    tb_copy(s->name, sizeof s->name, name && name[0] ? name : id);
    tb_copy(s->source, sizeof s->source, source ? source : "");
    return t->nspeakers++;
}

/* how many bytes the UTF-8 character starting at p takes; 0 when it is not one */
static size_t character(const unsigned char *p)
{
    if (p[0] < 0x80) return 1;
    size_t n = p[0] >= 0xf0 ? 4 : p[0] >= 0xe0 ? 3 : p[0] >= 0xc2 ? 2 : 0;
    if (n == 0 || p[0] > 0xf4) return 0;
    for (size_t i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80) return 0;
    return n;
}

/* A line's text as it is kept: valid UTF-8 only, no control characters, runs of spaces as one, no space
 * at either end. The result is never longer than the text. */
static char *tidy(const char *text)
{
    char *out = malloc(strlen(text) + 1);
    if (!out) return NULL;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        size_t n = character(p);
        if (n == 0) {
            p++;
            continue;
        }
        if (n == 1 && (*p < 0x20 || *p == 0x7f || *p == ' ')) {
            if (len > 0 && out[len - 1] != ' ') out[len++] = ' ';
            p++;
            continue;
        }
        memcpy(out + len, p, n);
        len += n;
        p += n;
    }
    while (len > 0 && out[len - 1] == ' ') len--;
    out[len] = '\0';
    return out;
}

/* is anything said in it (a letter, a digit)? */
static bool says_something(const char *text)
{
    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
        if (*p >= 0x80 || isalnum(*p)) return true;
    return false;
}

bool tb_transcript_add(tb_transcript *t, double start, double end, int speaker, const char *text)
{
    if (speaker < 0 || speaker >= t->nspeakers || !text) return false;
    char *kept = tidy(text);
    if (!kept) return false;
    if (!says_something(kept)) {
        free(kept);
        return false;
    }
    if (t->nlines == t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 256;
        tb_line *grown = realloc(t->lines, cap * sizeof *grown);
        if (!grown) {
            free(kept);
            return false;
        }
        t->lines = grown;
        t->cap = cap;
    }
    if (!(start >= 0.0)) start = 0.0;
    if (!(end >= start)) end = start;
    t->lines[t->nlines++] = (tb_line){.start = start, .end = end, .speaker = speaker, .text = kept};
    return true;
}

void tb_transcript_sort(tb_transcript *t)
{
    /* a merge sort: lines that start together stay in the order they came in */
    tb_line *tmp = malloc((t->nlines ? t->nlines : 1) * sizeof *tmp);
    if (!tmp) return;
    for (size_t width = 1; width < t->nlines; width *= 2) {
        for (size_t lo = 0; lo < t->nlines; lo += 2 * width) {
            size_t mid = lo + width < t->nlines ? lo + width : t->nlines;
            size_t hi = lo + 2 * width < t->nlines ? lo + 2 * width : t->nlines;
            size_t a = lo, b = mid, k = lo;
            while (a < mid && b < hi) tmp[k++] = t->lines[b].start < t->lines[a].start ? t->lines[b++] : t->lines[a++];
            while (a < mid) tmp[k++] = t->lines[a++];
            while (b < hi) tmp[k++] = t->lines[b++];
        }
        memcpy(t->lines, tmp, t->nlines * sizeof *tmp);
    }
    free(tmp);
}

/* lower case, letters and digits only, one space between words: what two hearings of a sentence share */
static char *plain(const char *text)
{
    char *out = malloc(strlen(text) + 1);
    if (!out) return NULL;
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p >= 0x80 || isalnum(*p)) {
            out[len++] = (char)tolower(*p);
        } else if (*p == '\'' && len > 0 && out[len - 1] != ' ' && (p[1] >= 0x80 || isalnum(p[1]))) {
            out[len++] = '\''; /* l'homme, don't: one word */
        } else if (len > 0 && out[len - 1] != ' ') {
            out[len++] = ' ';
        }
    }
    while (len > 0 && out[len - 1] == ' ') len--;
    out[len] = '\0';
    return out;
}

/* Sentences Whisper learnt from subtitle files and says over noise or music; nobody says them in a
 * meeting. Compared with the line's plain form, and only for short lines. */
static bool invented(const char *text)
{
    static const char *const marks[] = {
        "amara org", "sous titrage", "sous titres realises", "sous titres réalisés", "sous titres par",
        "subtitles by", "subtitled by", "thanks for watching", "thank you for watching",
        "merci d'avoir regardé", "merci d'avoir regarde", "untertitel der amara", "untertitel im auftrag",
        /* the punctuated words the recogniser is shown first (scribe.c, style_for), said back over noise */
        "so let's get started what do you think", "alors on commence qu'est ce que tu en penses",
        "also fangen wir an was meinst du", "entonces empecemos qué te parece", "allora cominciamo che ne pensi",
        "então vamos começar o que você acha", "dus laten we beginnen wat denk jij",
    };
    if (strlen(text) > 90) return false;
    for (size_t i = 0; i < TB_LEN(marks); i++)
        if (strstr(text, marks[i])) return true;
    return false;
}

static void drop_marked(tb_transcript *t, const bool *out)
{
    size_t kept = 0;
    for (size_t i = 0; i < t->nlines; i++) {
        if (out[i]) {
            free(t->lines[i].text);
            continue;
        }
        t->lines[kept++] = t->lines[i];
    }
    t->nlines = kept;
}

void tb_transcript_clean(tb_transcript *t)
{
    if (t->nlines == 0) return;
    bool *out = calloc(t->nlines, sizeof *out);
    char **last = calloc(TB_SPEAKER_MAX, sizeof *last); /* each speaker's previous line, plain */
    int *run = calloc(TB_SPEAKER_MAX, sizeof *run);
    if (out && last && run) {
        for (size_t i = 0; i < t->nlines; i++) {
            const tb_line *l = &t->lines[i];
            char *p = plain(l->text);
            if (!p) continue;
            if (invented(p)) {
                out[i] = true;
                t->dropped++;
                free(p);
                continue;
            }
            /* the same sentence a third time in a row: the recogniser going round in circles */
            if (last[l->speaker] && strcmp(last[l->speaker], p) == 0) {
                if (++run[l->speaker] >= 2) {
                    out[i] = true;
                    t->dropped++;
                }
                free(p);
                continue;
            }
            free(last[l->speaker]);
            last[l->speaker] = p;
            run[l->speaker] = 0;
        }
        drop_marked(t, out);
    }
    if (last)
        for (int i = 0; i < TB_SPEAKER_MAX; i++) free(last[i]);
    free(last);
    free(run);
    free(out);
}

/* the words of a plain text as numbers (a hash each); returns how many */
static size_t hashes(const char *plain_text, uint32_t *out, size_t max)
{
    size_t n = 0;
    const char *p = plain_text;
    while (*p && n < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        uint32_t h = 2166136261u;
        while (*p && *p != ' ') h = (h ^ (unsigned char)*p++) * 16777619u;
        out[n++] = h;
    }
    return n;
}

double tb_words_echo(const char *said, const char *heard)
{
    double share = 0.0;
    char *a = plain(said), *b = plain(heard);
    uint32_t *wa = malloc(MAX_WORDS * sizeof *wa), *wb = malloc(MAX_WORDS * sizeof *wb);
    size_t *row = calloc(MAX_WORDS + 1, sizeof *row);
    if (a && b && wa && wb && row) {
        size_t na = hashes(a, wa, MAX_WORDS), nb = hashes(b, wb, MAX_WORDS);
        /* the longest run of said's words found in heard in the same order (not necessarily side by side) */
        for (size_t i = 0; i < na; i++) {
            size_t diagonal = 0;
            for (size_t k = 0; k < nb; k++) {
                size_t above = row[k + 1];
                row[k + 1] = wa[i] == wb[k] ? diagonal + 1 : (row[k] > above ? row[k] : above);
                diagonal = above;
            }
        }
        if (na > 0) share = (double)row[nb] / (double)na;
    }
    free(a);
    free(b);
    free(wa);
    free(wb);
    free(row);
    return share;
}

static size_t count_words(const char *text)
{
    size_t n = 0;
    bool in = false;
    for (const char *p = text; *p; p++) {
        if (*p != ' ' && !in) n++;
        in = *p != ' ';
    }
    return n;
}

void tb_transcript_drop_echo(tb_transcript *t, const char *of, const char *in)
{
    if (t->nlines == 0) return;
    bool *out = calloc(t->nlines, sizeof *out);
    if (!out) return;
    for (size_t i = 0; i < t->nlines; i++) {
        const tb_line *l = &t->lines[i];
        if (!tb_streq(t->speakers[l->speaker].source, in) || count_words(l->text) < ECHO_MIN_WORDS) continue;
        /* everything the other source says around this line, as one text */
        size_t size = 1;
        for (size_t k = 0; k < t->nlines; k++) {
            const tb_line *o = &t->lines[k];
            if (o->start > l->end + ECHO_MARGIN) break;
            if (o->end < l->start - ECHO_MARGIN || !tb_streq(t->speakers[o->speaker].source, of)) continue;
            size += strlen(o->text) + 1;
        }
        if (size == 1) continue;
        char *heard = malloc(size);
        if (!heard) continue;
        size_t len = 0;
        for (size_t k = 0; k < t->nlines; k++) {
            const tb_line *o = &t->lines[k];
            if (o->start > l->end + ECHO_MARGIN) break;
            if (o->end < l->start - ECHO_MARGIN || !tb_streq(t->speakers[o->speaker].source, of)) continue;
            size_t n = strlen(o->text);
            memcpy(heard + len, o->text, n);
            heard[len + n] = ' ';
            len += n + 1;
        }
        heard[len] = '\0';
        if (tb_words_echo(l->text, heard) >= ECHO_SHARE) {
            out[i] = true;
            t->echoes++;
        }
        free(heard);
    }
    drop_marked(t, out);
    free(out);
}

void tb_transcript_tally(tb_transcript *t)
{
    int to[TB_SPEAKER_MAX];
    bool used[TB_SPEAKER_MAX] = {false};
    for (int i = 0; i < t->nspeakers; i++) t->speakers[i].seconds = 0.0;
    for (size_t i = 0; i < t->nlines; i++) {
        const tb_line *l = &t->lines[i];
        used[l->speaker] = true;
        t->speakers[l->speaker].seconds += l->end - l->start;
    }
    int kept = 0;
    for (int i = 0; i < t->nspeakers; i++) {
        to[i] = kept;
        if (used[i])
            t->speakers[kept++] = t->speakers[i];
        else
            free(t->speakers[i].voice);
    }
    t->nspeakers = kept;
    for (size_t i = 0; i < t->nlines; i++) t->lines[i].speaker = to[t->lines[i].speaker];
}

bool tb_transcript_rename(tb_transcript *t, const char *id, const char *name)
{
    for (int i = 0; i < t->nspeakers; i++) {
        if (!tb_streq(t->speakers[i].id, id)) continue;
        char clean[sizeof t->speakers[i].name];
        tb_copy(clean, sizeof clean, name);
        char *tidied = tidy(clean);
        if (!tidied) return false;
        /* a name is one line and says something; an empty one goes back to the id */
        tb_copy(t->speakers[i].name, sizeof t->speakers[i].name, tidied[0] ? tidied : id);
        free(tidied);
        return true;
    }
    return false;
}

bool tb_transcript_set_voice(tb_transcript *t, int speaker, const float *voice, size_t dim)
{
    if (speaker < 0 || speaker >= t->nspeakers || !voice || dim == 0 || dim > TB_SPEAKER_DIM) return false;
    float *copy = malloc(dim * sizeof *copy);
    if (!copy) return false;
    memcpy(copy, voice, dim * sizeof *copy);
    free(t->speakers[speaker].voice);
    t->speakers[speaker].voice = copy;
    t->speakers[speaker].dim = dim;
    return true;
}

static void put_json(FILE *f, const char *text)
{
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '"' || *p == '\\')
            fprintf(f, "\\%c", *p);
        else if (*p == '\n')
            fputs("\\n", f);
        else if (*p < 0x20 || *p == 0x7f)
            fprintf(f, "\\u%04x", (unsigned)*p);
        else
            fputc(*p, f);
    }
    fputc('"', f);
}

/* open PATH.part for writing; done() moves it into place or removes it */
static FILE *begin(const char *path, char *part, size_t partlen, char *err, size_t errlen)
{
    if (snprintf(part, partlen, "%s.part", path) >= (int)partlen) {
        snprintf(err, errlen, "that path is too long");
        return NULL;
    }
    FILE *f = fopen(part, "w");
    if (!f) snprintf(err, errlen, "%s: %s", part, strerror(errno));
    return f;
}

static bool done(FILE *f, const char *part, const char *path, char *err, size_t errlen)
{
    bool ok = fflush(f) == 0 && !ferror(f);
    if (fclose(f) != 0) ok = false;
    if (ok && rename(part, path) != 0) ok = false;
    if (!ok) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        unlink(part);
    }
    return ok;
}

bool tb_transcript_write_json(const tb_transcript *t, const char *path, char *err, size_t errlen)
{
    char part[TB_PATH];
    FILE *f = begin(path, part, sizeof part, err, errlen);
    if (!f) return false;
    fputs(t->live ? "{\"tapebox_transcript\":1,\n\"live\":true,\n\"recording\":" : "{\"tapebox_transcript\":1,\n\"recording\":", f);
    put_json(f, t->recording);
    fprintf(f, ",\n\"seconds\":%.3f,\n\"language\":", t->seconds);
    put_json(f, t->language);
    fputs(",\n\"language_name\":", f);
    put_json(f, t->language_name);
    fputs(",\n\"model\":", f);
    put_json(f, t->model);
    fputs(",\n\"made\":", f);
    put_json(f, t->made);
    fprintf(f, ",\n\"dropped\":%zu,\n\"echoes\":%zu,\n\"speakers\":[", t->dropped, t->echoes);
    for (int i = 0; i < t->nspeakers; i++) {
        const tb_speaker *s = &t->speakers[i];
        fputs(i ? ",\n{\"id\":" : "\n{\"id\":", f);
        put_json(f, s->id);
        fputs(",\"name\":", f);
        put_json(f, s->name);
        fputs(",\"source\":", f);
        put_json(f, s->source);
        fprintf(f, ",\"seconds\":%.2f,\"known\":%s", s->seconds, s->known ? "true" : "false");
        if (s->voice) {
            fputs(",\"voice\":[", f);
            for (size_t d = 0; d < s->dim; d++) fprintf(f, d ? ",%.5f" : "%.5f", (double)s->voice[d]);
            fputc(']', f);
        }
        fputc('}', f);
    }
    fputs("\n],\n\"lines\":[", f);
    for (size_t i = 0; i < t->nlines; i++) {
        const tb_line *l = &t->lines[i];
        fprintf(f, "%s\n{\"start\":%.2f,\"end\":%.2f,\"speaker\":", i ? "," : "", l->start, l->end);
        put_json(f, t->speakers[l->speaker].id);
        fputs(",\"text\":", f);
        put_json(f, l->text);
        fputc('}', f);
    }
    fputs("\n]}\n", f);
    return done(f, part, path, err, errlen);
}

bool tb_transcript_write_text(const tb_transcript *t, const char *path, char *err, size_t errlen)
{
    char part[TB_PATH], clock[16], title[sizeof t->recording];
    FILE *f = begin(path, part, sizeof part, err, errlen);
    if (!f) return false;
    tb_copy(title, sizeof title, t->recording);
    char *dot = strrchr(title, '.');
    if (dot && dot != title) *dot = '\0';
    tb_clock(t->seconds, clock, sizeof clock);
    fprintf(f, "%s\nLength %s", title, clock);
    if (t->language_name[0]) fprintf(f, ", %s", t->language_name);
    if (t->nspeakers > 1) {
        fputs(", with ", f);
        for (int i = 0; i < t->nspeakers; i++)
            fprintf(f, "%s%s", i == 0 ? "" : i == t->nspeakers - 1 ? " and " : ", ", t->speakers[i].name);
    }
    fputs("\n", f);
    if (t->nlines == 0) fputs("\nNobody speaks in this recording.\n", f);
    size_t length = 0;
    for (size_t i = 0; i < t->nlines; i++) {
        const tb_line *l = &t->lines[i], *before = i ? &t->lines[i - 1] : NULL;
        size_t n = strlen(l->text);
        /* a paragraph goes on while the same voice goes on without a long silence */
        if (before && before->speaker == l->speaker && l->start - before->end < PARAGRAPH_GAP &&
            length + n < PARAGRAPH_BYTES) {
            fprintf(f, " %s", l->text);
            length += n + 1;
            continue;
        }
        tb_clock(l->start, clock, sizeof clock);
        if (t->nspeakers > 1)
            fprintf(f, "%s\n[%s] %s: %s", before ? "\n" : "", clock, t->speakers[l->speaker].name, l->text);
        else
            fprintf(f, "%s\n[%s] %s", before ? "\n" : "", clock, l->text);
        length = n;
    }
    if (t->nlines) fputs("\n", f);
    return done(f, part, path, err, errlen);
}

static char *whole_file(const char *path, size_t *len, char *err, size_t errlen)
{
    FILE *f = fopen(path, "re");
    if (!f) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return NULL;
    }
    size_t cap = 1 << 16, n = 0;
    char *text = malloc(cap);
    while (text) {
        n += fread(text + n, 1, cap - n, f);
        if (n < cap) break;
        if (cap >= MAX_FILE) {
            free(text);
            text = NULL;
            break;
        }
        cap *= 2;
        char *grown = realloc(text, cap);
        if (!grown) free(text);
        text = grown;
    }
    bool failed = ferror(f) != 0;
    fclose(f);
    if (!text || failed) {
        snprintf(err, errlen, "%s: cannot be read", path);
        free(text);
        return NULL;
    }
    *len = n;
    return text;
}

static bool read_speakers(tb_jr *j, tb_transcript *t)
{
    if (!tb_jr_enter(j, '[')) return false;
    while (tb_jr_item(j)) {
        char key[32], id[sizeof t->speakers[0].id] = "", name[sizeof t->speakers[0].name] = "";
        char source[sizeof t->speakers[0].source] = "";
        bool known = false;
        float *voice = NULL;
        size_t dim = 0;
        double value = 0.0;
        if (!tb_jr_enter(j, '{')) return false;
        while (tb_jr_key(j, key, sizeof key)) {
            if (tb_streq(key, "id")) {
                tb_jr_copy(j, id, sizeof id);
            } else if (tb_streq(key, "name")) {
                tb_jr_copy(j, name, sizeof name);
            } else if (tb_streq(key, "source")) {
                tb_jr_copy(j, source, sizeof source);
            } else if (tb_streq(key, "known")) {
                tb_jr_bool(j, &known);
            } else if (tb_streq(key, "voice") && !voice) {
                voice = malloc(TB_SPEAKER_DIM * sizeof *voice);
                if (!voice || !tb_jr_enter(j, '[')) {
                    j->bad = true;
                    break;
                }
                while (tb_jr_item(j)) {
                    if (!tb_jr_number(j, &value) || dim >= TB_SPEAKER_DIM) {
                        j->bad = true;
                        break;
                    }
                    voice[dim++] = (float)value;
                }
            } else {
                tb_jr_skip(j);
            }
        }
        int at = j->bad || !id[0] ? -1 : tb_transcript_speaker(t, id, name, source);
        if (at >= 0) {
            t->speakers[at].known = known;
            if (voice && dim > 0) (void)tb_transcript_set_voice(t, at, voice, dim);
        }
        free(voice);
        if (at < 0) return false;
        /* a line may have named this speaker before the table did */
        if (name[0]) tb_copy(t->speakers[at].name, sizeof t->speakers[at].name, name);
        if (source[0]) tb_copy(t->speakers[at].source, sizeof t->speakers[at].source, source);
    }
    return !j->bad;
}

static bool read_lines(tb_jr *j, tb_transcript *t)
{
    if (!tb_jr_enter(j, '[')) return false;
    while (tb_jr_item(j)) {
        char key[32], id[sizeof t->speakers[0].id] = "";
        double start = 0.0, end = 0.0;
        char *text = NULL;
        if (!tb_jr_enter(j, '{')) return false;
        while (tb_jr_key(j, key, sizeof key)) {
            if (tb_streq(key, "start")) {
                tb_jr_number(j, &start);
            } else if (tb_streq(key, "end")) {
                tb_jr_number(j, &end);
            } else if (tb_streq(key, "speaker")) {
                tb_jr_copy(j, id, sizeof id);
            } else if (tb_streq(key, "text")) {
                free(text);
                tb_jr_text(j, &text);
            } else {
                tb_jr_skip(j);
            }
        }
        int speaker = j->bad || !id[0] ? -1 : tb_transcript_speaker(t, id, NULL, NULL);
        if (speaker >= 0 && text) (void)tb_transcript_add(t, start, end, speaker, text);
        free(text);
        if (speaker < 0) return false;
    }
    return !j->bad;
}

bool tb_transcript_read_json(tb_transcript *t, const char *path, char *err, size_t errlen)
{
    size_t len = 0;
    char *text = whole_file(path, &len, err, errlen);
    if (!text) return false;
    tb_jr j;
    char key[32];
    double number = 0.0;
    bool ours = false;
    tb_transcript_init(t);
    tb_jr_open(&j, text, len);
    bool ok = tb_jr_enter(&j, '{');
    while (ok && tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "tapebox_transcript")) {
            ours = tb_jr_number(&j, &number) && number >= 1.0;
        } else if (tb_streq(key, "live")) {
            tb_jr_bool(&j, &t->live);
        } else if (tb_streq(key, "recording")) {
            tb_jr_copy(&j, t->recording, sizeof t->recording);
        } else if (tb_streq(key, "language")) {
            tb_jr_copy(&j, t->language, sizeof t->language);
        } else if (tb_streq(key, "language_name")) {
            tb_jr_copy(&j, t->language_name, sizeof t->language_name);
        } else if (tb_streq(key, "model")) {
            tb_jr_copy(&j, t->model, sizeof t->model);
        } else if (tb_streq(key, "made")) {
            tb_jr_copy(&j, t->made, sizeof t->made);
        } else if (tb_streq(key, "seconds")) {
            tb_jr_number(&j, &t->seconds);
        } else if (tb_streq(key, "dropped")) {
            if (tb_jr_number(&j, &number) && number >= 0.0) t->dropped = number < 1e12 ? (size_t)number : 0;
        } else if (tb_streq(key, "echoes")) {
            if (tb_jr_number(&j, &number) && number >= 0.0) t->echoes = number < 1e12 ? (size_t)number : 0;
        } else if (tb_streq(key, "speakers")) {
            ok = read_speakers(&j, t);
        } else if (tb_streq(key, "lines")) {
            ok = read_lines(&j, t);
        } else {
            tb_jr_skip(&j);
        }
    }
    ok = ok && !j.bad && ours;
    free(text);
    if (!ok) {
        snprintf(err, errlen, "%s: not a transcript this program wrote", path);
        tb_transcript_free(t);
        return false;
    }
    tb_transcript_sort(t);
    return true;
}
