#include "subs.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sharehtml.h"
#include "util.h"

/* the length of the valid UTF-8 character at s (1..4), 0 when the bytes are not one (stray, overlong,
 * surrogate, beyond U+10FFFF) */
static size_t u8len(const unsigned char *s)
{
    if (s[0] < 0x80) return 1;
    size_t n = s[0] >= 0xf0 ? 4 : s[0] >= 0xe0 ? 3 : s[0] >= 0xc2 ? 2 : 0;
    if (n == 0 || s[0] > 0xf4) return 0;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xc0) != 0x80) return 0;
    if (n == 3 && ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] >= 0xa0))) return 0;
    if (n == 4 && ((s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] >= 0x90))) return 0;
    return n;
}

/* a copy that is safe to put in a subtitle file: invalid bytes become U+FFFD, control characters (C0, DEL,
 * C1, line and paragraph separators) become spaces so that no cue can be split or forged */
static char *sanitize(const char *s)
{
    size_t n = strlen(s);
    char *out = malloc(n * 3 + 1);
    if (!out) return NULL;
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        size_t k = u8len(p);
        if (k == 0) {
            memcpy(out + o, "\xef\xbf\xbd", 3);
            o += 3;
            p++;
            continue;
        }
        bool ctl = p[0] < 0x20 || p[0] == 0x7f || (p[0] == 0xc2 && p[1] >= 0x80 && p[1] < 0xa0) ||
                   (p[0] == 0xe2 && p[1] == 0x80 && (p[2] == 0xa8 || p[2] == 0xa9));
        if (ctl) {
            out[o++] = ' ';
        } else {
            memcpy(out + o, p, k);
            o += k;
        }
        p += k;
    }
    out[o] = '\0';
    return out;
}

static size_t cp_count(const char *s, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        if (((unsigned char)s[i] & 0xc0) != 0x80) n++;
    return n;
}

char *tb_sub_wrap(const char *text, int width)
{
    if (width < 1) width = 1;
    size_t n = strlen(text);
    char *out = malloc(n * 2 + 2); /* a break is added at most once per byte */
    if (!out) return NULL;
    size_t o = 0;
    int col = 0;
    const char *p = text;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *w = p;
        int wcp = 0;
        while (*p && *p != ' ') {
            size_t k = u8len((const unsigned char *)p);
            p += k ? k : 1;
            wcp++;
        }
        if (col > 0 && col + 1 + wcp <= width) {
            out[o++] = ' ';
            col++;
        } else if (col > 0) {
            out[o++] = '\n';
            col = 0;
        }
        while (w < p) {
            size_t k = u8len((const unsigned char *)w);
            if (k == 0 || w + k > p) k = 1;
            if (col == width) {
                out[o++] = '\n';
                col = 0;
            }
            memcpy(out + o, w, k);
            o += k;
            w += k;
            col++;
        }
    }
    out[o] = '\0';
    return out;
}

bool tb_transcript_cut(const tb_transcript *t, double from, double to, tb_transcript *out)
{
    tb_transcript_init(out);
    tb_copy(out->recording, sizeof out->recording, t->recording);
    tb_copy(out->language, sizeof out->language, t->language);
    tb_copy(out->language_name, sizeof out->language_name, t->language_name);
    tb_copy(out->model, sizeof out->model, t->model);
    tb_copy(out->made, sizeof out->made, t->made);
    out->seconds = to > 0.0 ? to - from : t->seconds - from;
    out->nspeakers = t->nspeakers;
    for (int i = 0; i < t->nspeakers; i++) {
        out->speakers[i] = t->speakers[i];
        out->speakers[i].voice = NULL; /* the picture of a voice is of no use to a subtitle */
        out->speakers[i].dim = 0;
    }
    for (size_t i = 0; i < t->nlines; i++) {
        const tb_line *l = &t->lines[i];
        bool zero = !(l->end > l->start);
        bool in = zero ? (l->start >= from && (to <= 0.0 || l->start < to))
                       : (l->end > from && (to <= 0.0 || l->start < to));
        if (!in) continue;
        double s = l->start > from ? l->start : from;
        double e = l->end;
        if (to > 0.0 && e > to) e = to;
        if (zero) e = s;
        if (!tb_transcript_add(out, s - from, e - from, l->speaker, l->text)) {
            tb_transcript_free(out);
            return false;
        }
    }
    return true;
}

static double round_ms(double x) { return round(x * 1000.0) / 1000.0; }

static bool cues_push(tb_cues *c, double start, double end, int speaker, const char *text, size_t len, size_t prefix)
{
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 64;
        tb_cue *grown = realloc(c->v, cap * sizeof *grown);
        if (!grown) return false;
        c->v = grown;
        c->cap = cap;
    }
    char *copy = malloc(len + 1);
    if (!copy) return false;
    memcpy(copy, text, len);
    copy[len] = '\0';
    if (end < start + 0.001) end = start + 0.001; /* a cue is never empty in time */
    c->v[c->n++] = (tb_cue){.start = start, .end = end, .speaker = speaker, .text = copy, .prefix = prefix};
    return true;
}

/* the bytes at the start of text that hold the first *marks bytes other than spaces and row breaks (the
 * marks found are taken off *marks, so a name longer than one cue goes on in the next): the
 * wrap only drops, keeps or turns spaces into breaks, so the name's own bytes come first, in order */
static size_t prefix_bytes(const char *text, size_t len, size_t *marks)
{
    size_t i = 0;
    for (; i < len && *marks > 0; i++)
        if (text[i] != ' ' && text[i] != '\n') (*marks)--;
    return i;
}

/* one line of speech into cues; rows are the wrapped text, the first `marks` bytes other than spaces are
 * the speaker's "Name:" */
static bool line_cues(tb_cues *c, const tb_line *l, const char *rows, double limit, size_t marks)
{
    const char *row[4096]; /* row starts; a line that needs more is cut to fit (a recogniser's runaway) */
    size_t len[4096], nrows = 0, total = 0;
    for (const char *p = rows; *p && nrows < TB_LEN(row);) {
        const char *nl = strchr(p, '\n');
        size_t k = nl ? (size_t)(nl - p) : strlen(p);
        row[nrows] = p;
        len[nrows] = k;
        total += cp_count(p, k);
        nrows++;
        p += k + (nl ? 1 : 0);
    }
    if (nrows == 0 || total == 0) return true;
    double start = l->start, end = l->end > l->start ? l->end : l->start + TB_SUB_MIN;
    if (end > limit && limit > start) end = limit; /* never past the end of the audio */
    size_t done = 0;
    double from = round_ms(start);
    for (size_t r = 0; r < nrows; r += TB_SUB_ROWS) {
        size_t last = r + TB_SUB_ROWS < nrows ? r + TB_SUB_ROWS : nrows;
        for (size_t k = r; k < last; k++) done += cp_count(row[k], len[k]);
        double to = last == nrows ? round_ms(end) : round_ms(start + (end - start) * (double)done / (double)total);
        const char *first = row[r];
        size_t span = (size_t)(row[last - 1] + len[last - 1] - first);
        size_t prefix = marks > 0 ? prefix_bytes(first, span, &marks) : 0;
        if (!cues_push(c, from, to, l->speaker, first, span, prefix)) return false;
        from = to;
    }
    return true;
}

bool tb_cues_build(tb_cues *c, const tb_transcript *t)
{
    memset(c, 0, sizeof *c);
    for (size_t i = 0; i < t->nlines; i++) {
        const tb_line *l = &t->lines[i];
        const char *name = l->speaker >= 0 && l->speaker < t->nspeakers ? t->speakers[l->speaker].name : "";
        size_t n = strlen(name) + strlen(l->text) + 3;
        char *joined = malloc(n);
        if (!joined) return false;
        snprintf(joined, n, "%s%s%s", name, name[0] ? ": " : "", l->text);
        char *clean = sanitize(joined);
        free(joined);
        size_t marks = 0; /* the name and its ':', spaces left out */
        if (clean && name[0]) {
            char *head = sanitize(name);
            if (!head) {
                free(clean);
                return false;
            }
            for (const char *p = head; *p; p++) marks += *p != ' ';
            marks++;
            free(head);
        }
        char *rows = clean ? tb_sub_wrap(clean, TB_SUB_WIDTH) : NULL;
        free(clean);
        if (!rows) return false;
        bool ok = line_cues(c, l, rows, t->seconds, marks);
        free(rows);
        if (!ok) return false;
    }
    return true;
}

void tb_cues_free(tb_cues *c)
{
    for (size_t i = 0; i < c->n; i++) free(c->v[i].text);
    free(c->v);
    memset(c, 0, sizeof *c);
}

void tb_sub_time(double s, char sep, char *out, size_t n)
{
    long long ms = (s > 0.0 && s < 3.6e8) ? llround(s * 1000.0) : 0;
    snprintf(out, n, "%02lld:%02lld:%02lld%c%03lld", ms / 3600000, (ms / 60000) % 60, (ms / 1000) % 60, sep, ms % 1000);
}

static void put_escaped(FILE *f, const char *s)
{
    for (; *s; s++) {
        if (*s == '&')
            fputs("&amp;", f);
        else if (*s == '<')
            fputs("&lt;", f);
        else if (*s == '>')
            fputs("&gt;", f);
        else
            fputc(*s, f);
    }
}

/* SRT has no escaping, and players honour <b>, {\an8} and read "-->" as a timing line: the characters that
 * do it are swapped for look-alikes (U+2039/U+203A single angle quotes, U+FF5B/U+FF5D full-width braces),
 * so what was said stays visible as text and "-->" cannot occur */
static void put_srt_safe(FILE *f, const char *s)
{
    for (; *s; s++) {
        if (*s == '<')
            fputs("\xe2\x80\xb9", f);
        else if (*s == '>')
            fputs("\xe2\x80\xba", f);
        else if (*s == '{')
            fputs("\xef\xbd\x9b", f);
        else if (*s == '}')
            fputs("\xef\xbd\x9d", f);
        else
            fputc(*s, f);
    }
}

static bool write_cues(FILE *f, const tb_cues *c, bool vtt)
{
    char a[24], b[24];
    if (vtt) fputs("WEBVTT\n\n", f);
    for (size_t i = 0; i < c->n; i++) {
        tb_sub_time(c->v[i].start, vtt ? '.' : ',', a, sizeof a);
        tb_sub_time(c->v[i].end, vtt ? '.' : ',', b, sizeof b);
        if (!vtt) fprintf(f, "%zu\n", i + 1);
        fprintf(f, "%s --> %s\n", a, b);
        if (vtt)
            put_escaped(f, c->v[i].text);
        else
            put_srt_safe(f, c->v[i].text);
        fputs("\n\n", f);
    }
    return !ferror(f);
}

bool tb_sub_write_srt(FILE *f, const tb_cues *c) { return write_cues(f, c, false); }
bool tb_sub_write_vtt(FILE *f, const tb_cues *c) { return write_cues(f, c, true); }

void tb_sub_time_ass(double s, char *out, size_t n)
{
    long long cs = (s > 0.0 && s < 3.6e7) ? llround(s * 100.0) : 0;
    snprintf(out, n, "%lld:%02lld:%02lld.%02lld", cs / 360000, (cs / 6000) % 60, (cs / 100) % 60, cs % 100);
}

/* text for an ASS event: a row break is "\N"; braces open override tags and a backslash starts one, so they
 * become their full-width look-alikes and what was said stays text; at most max code points (then "…") */
static void put_ass(FILE *f, const char *s, size_t len, size_t max)
{
    size_t cps = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if ((ch & 0xc0) != 0x80 && cps++ == max) {
            fputs("\xe2\x80\xa6", f);
            return;
        }
        if (ch == '\n')
            fputs("\\N", f);
        else if (ch == '{')
            fputs("\xef\xbd\x9b", f);
        else if (ch == '}')
            fputs("\xef\xbd\x9d", f);
        else if (ch == '\\')
            fputs("\xef\xbc\xbc", f);
        else
            fputc(ch, f);
    }
}

/* "#be78ff" -> "&HFF78BE&": ASS writes colours blue first */
static void put_ass_color(FILE *f, int speaker)
{
    unsigned long rgb = strtoul(tb_speaker_colors[(speaker < 0 ? 0 : speaker) % 8] + 1, NULL, 16);
    fprintf(f, "&H%02lX%02lX%02lX&", rgb & 0xff, (rgb >> 8) & 0xff, (rgb >> 16) & 0xff);
}

#define TB_ASS_TITLE_MAX 40 /* code points of the title on the frame: one row at 48 px */
#define TB_ASS_NAME_MAX 24  /* code points of a speaker's name in the legend */

static void put_ass_clean(FILE *f, const char *s, size_t max)
{
    char *clean = sanitize(s);
    if (clean) put_ass(f, clean, strlen(clean), max);
    free(clean);
}

bool tb_sub_write_ass(FILE *f, const tb_cues *c, const tb_transcript *t, const char *title, double seconds)
{
    char a[24], b[24];
    fputs("[Script Info]\n"
          "ScriptType: v4.00+\n"
          "PlayResX: 1280\n"
          "PlayResY: 720\n"
          "WrapStyle: 2\n" /* the rows are already cut to TB_SUB_WIDTH: libass must not wrap them again */
          "ScaledBorderAndShadow: yes\n"
          "\n"
          "[V4+ Styles]\n"
          "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
          "Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, "
          "Alignment, MarginL, MarginR, MarginV, Encoding\n"
          /* white on a black outline with a soft shadow: readable over anything, on a phone too */
          "Style: Sub,Sans,44,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,-1,0,0,0,100,100,0,0,1,3,1,2,80,80,44,1\n"
          /* the palette's text colour; the outline is the background's, so it only softens the edges */
          "Style: Head,Sans,30,&H00E6BEC8,&H00E6BEC8,&H00220F14,&H00220F14,0,0,0,0,100,100,0,0,1,1,0,7,60,60,50,1\n"
          "\n"
          "[Events]\n"
          "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n",
          f);
    tb_sub_time_ass(0.0, a, sizeof a);
    tb_sub_time_ass(seconds, b, sizeof b);
    fprintf(f, "Dialogue: 0,%s,%s,Head,,0,0,0,,{\\an7\\pos(60,50)\\fs48\\b1\\c&HFF78BE&}", a, b);
    put_ass_clean(f, title, TB_ASS_TITLE_MAX);
    fputs("{\\fs30\\b0}", f);
    /* the legend: speakers who say something here, at most four rows */
    bool speaks[TB_LEN(t->speakers)];
    int n = 0;
    memset(speaks, 0, sizeof speaks);
    for (size_t i = 0; i < t->nlines; i++) {
        int k = t->lines[i].speaker;
        if (k >= 0 && k < t->nspeakers && !speaks[k]) speaks[k] = true, n++;
    }
    int per_row = (n + 3) / 4, in_row = per_row;
    for (int k = 0; k < t->nspeakers; k++) {
        if (!speaks[k]) continue;
        fputs(in_row == per_row ? "\\N" : "    ", f);
        in_row = in_row == per_row ? 1 : in_row + 1;
        fputs("{\\c", f);
        put_ass_color(f, k);
        fputs("}\xe2\x97\x8f ", f);
        put_ass_clean(f, t->speakers[k].name, TB_ASS_NAME_MAX);
    }
    fputc('\n', f);
    for (size_t i = 0; i < c->n; i++) {
        const tb_cue *q = &c->v[i];
        size_t len = strlen(q->text), pre = q->prefix < len ? q->prefix : len;
        tb_sub_time_ass(q->start, a, sizeof a);
        tb_sub_time_ass(q->end, b, sizeof b);
        fprintf(f, "Dialogue: 1,%s,%s,Sub,,0,0,0,,", a, b);
        if (pre > 0) {
            fputs("{\\c", f);
            put_ass_color(f, q->speaker);
            fputc('}', f);
            put_ass(f, q->text, pre, SIZE_MAX);
            fputs("{\\r}", f);
        }
        put_ass(f, q->text + pre, len - pre, SIZE_MAX);
        fputc('\n', f);
    }
    return !ferror(f);
}
