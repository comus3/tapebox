#include "sharehtml.h"

#include <math.h>
#include <string.h>

#include "shareweb.h"

const char *const tb_speaker_colors[8] = {"#be78ff", "#ff6ec8", "#78dcff", "#f08c19",
                                          "#7ee0a0", "#ffd166", "#6f8fc4", "#e6a0ff"};

bool tb_b64_stream(FILE *in, FILE *out)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    /* a multiple of 3, so that only the last block can end in padding: an hour of audio never sits in memory */
    unsigned char in_buf[3 * 16384];
    char out_buf[4 * 16384];
    size_t got;
    while ((got = fread(in_buf, 1, sizeof in_buf, in)) > 0) {
        size_t o = 0;
        for (size_t i = 0; i < got; i += 3) {
            size_t left = got - i;
            unsigned w = (unsigned)in_buf[i] << 16 | (left > 1 ? (unsigned)in_buf[i + 1] << 8 : 0u) |
                         (left > 2 ? (unsigned)in_buf[i + 2] : 0u);
            out_buf[o++] = abc[w >> 18 & 63];
            out_buf[o++] = abc[w >> 12 & 63];
            out_buf[o++] = left > 1 ? abc[w >> 6 & 63] : '=';
            out_buf[o++] = left > 2 ? abc[w & 63] : '=';
        }
        if (fwrite(out_buf, 1, o, out) != o) return false;
        if (got < sizeof in_buf) break; /* fread only comes back short at the end or on an error */
    }
    return !ferror(in) && !ferror(out);
}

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

void tb_html_text(FILE *f, const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        size_t k = u8len(p);
        if (k == 0) {
            fputs("\xef\xbf\xbd", f);
            p++;
            continue;
        }
        switch (*p) {
        case '&': fputs("&amp;", f); break;
        case '<': fputs("&lt;", f); break;
        case '>': fputs("&gt;", f); break;
        case '"': fputs("&quot;", f); break;
        case '\'': fputs("&#39;", f); break;
        default:
            /* other control characters only make the HTML invalid: shown as a space */
            if ((*p < 0x20 && *p != '\t' && *p != '\n') || *p == 0x7f)
                fputc(' ', f);
            else
                fwrite(p, 1, k, f);
        }
        p += k;
    }
}

void tb_js_string(FILE *f, const char *s)
{
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p;) {
        size_t k = u8len(p);
        if (k == 0) {
            fputs("\\ufffd", f);
            p++;
            continue;
        }
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            fputc('\\', f);
            fputc(c, f);
        } else if (c == '\n') {
            fputs("\\n", f);
        } else if (c == '\t') {
            fputs("\\t", f);
        } else if (c < 0x20 || c == 0x7f || c == '<' || c == '>' || c == '&') {
            /* < > &: "</script>" or "<!--" inside the page's JSON can never end or bend the script element */
            fprintf(f, "\\u%04x", (unsigned)c);
        } else if (k == 3 && p[0] == 0xe2 && p[1] == 0x80 && (p[2] == 0xa8 || p[2] == 0xa9)) {
            fprintf(f, "\\u%04x", 0x2000u + p[2] - 0x80u); /* line breaks to older JavaScript */
        } else {
            fwrite(p, 1, k, f);
        }
        p += k;
    }
    fputc('"', f);
}

void tb_wave_svg(FILE *f, const float *peaks, int n)
{
    if (n < 1) n = 1, peaks = NULL;
    float loud = 0.0f;
    for (int i = 0; peaks && i < n; i++)
        if (peaks[i] > loud) loud = peaks[i];
    /* a quiet recording still fills the height: the shape matters, not the level */
    float gain = loud > 0.05f ? 1.0f / loud : 1.0f;
    fprintf(f, "<svg class=\"wave\" viewBox=\"0 0 %d 100\" preserveAspectRatio=\"none\" aria-hidden=\"true\">", n);
    fputs("<defs><linearGradient id=\"tb-grad\" x1=\"0\" x2=\"1\" y1=\"0\" y2=\"0\">"
          "<stop offset=\"0\" stop-color=\"#6e28c8\"/><stop offset=\".35\" stop-color=\"#be46e6\"/>"
          "<stop offset=\".7\" stop-color=\"#ff6ec8\"/><stop offset=\"1\" stop-color=\"#78dcff\"/></linearGradient>"
          "<clipPath id=\"tb-played\"><rect id=\"tb-played-rect\" x=\"0\" y=\"0\" width=\"0\" height=\"100\"/></clipPath></defs>",
          f);
    fputs("<path class=\"wave-base\" d=\"", f);
    for (int i = 0; i < n; i++) {
        float v = peaks ? peaks[i] * gain : 0.0f;
        if (!(v >= 0.0f)) v = 0.0f; /* NaN too */
        if (v > 1.0f) v = 1.0f;
        double half = (double)v * 48.0;
        if (half < 0.6) half = 0.6; /* silence stays a thin line, so the bar never looks broken */
        fprintf(f, "M%d.15 %.1fh.7v%.1fh-.7z", i, 50.0 - half, 2.0 * half);
    }
    fputs("\"/></svg>", f);
}

static void put_num(FILE *f, double v)
{
    fprintf(f, "%.3f", isfinite(v) ? v : 0.0); /* NaN or inf would leave JSON.parse, and the page, dead */
}

static void write_data(FILE *f, const tb_page *p)
{
    fputs("{\"title\":", f);
    tb_js_string(f, p->title ? p->title : "");
    fputs(",\"date\":", f);
    tb_js_string(f, p->date ? p->date : "");
    fputs(",\"seconds\":", f);
    put_num(f, p->seconds);
    fputs(",\"language\":", f);
    tb_js_string(f, p->language ? p->language : "");
    fputs(",\"colors\":[", f);
    for (int i = 0; i < 8; i++) {
        if (i) fputc(',', f);
        tb_js_string(f, tb_speaker_colors[i]);
    }
    fputs("],\"speakers\":[", f);
    const tb_transcript *t = p->tr;
    for (int i = 0; t && i < t->nspeakers; i++) {
        fputs(i ? ",{\"name\":" : "{\"name\":", f);
        tb_js_string(f, t->speakers[i].name);
        fputc('}', f);
    }
    fputs("],\"lines\":[", f);
    for (size_t i = 0; t && i < t->nlines; i++) {
        const tb_line *l = &t->lines[i];
        fputs(i ? ",{\"s\":" : "{\"s\":", f);
        put_num(f, l->start);
        fputs(",\"e\":", f);
        put_num(f, l->end);
        fprintf(f, ",\"k\":%d,\"t\":", l->speaker);
        tb_js_string(f, l->text ? l->text : "");
        fputc('}', f);
    }
    fputs("]}", f);
}

bool tb_page_write_template(FILE *f, const char *tmpl, const tb_page *p, char *err, size_t n)
{
    const char *at = tmpl;
    err[0] = '\0';
    while (true) {
        const char *m = strstr(at, "{{tb:");
        if (!m) {
            fputs(at, f);
            break;
        }
        fwrite(at, 1, (size_t)(m - at), f);
        const char *name = m + 5, *close = strstr(name, "}}");
        if (!close) {
            snprintf(err, n, "the page template has a marker that is not closed");
            return false;
        }
        size_t len = (size_t)(close - name);
#define IS(word) (len == sizeof word - 1 && memcmp(name, word, len) == 0)
        if (IS("title")) {
            tb_html_text(f, p->title ? p->title : "");
        } else if (IS("css")) {
            fputs(tb_web_css, f);
        } else if (IS("js")) {
            fputs(tb_web_js, f);
        } else if (IS("wave")) {
            tb_wave_svg(f, p->peaks, p->npeaks);
        } else if (IS("mime")) {
            tb_html_text(f, p->mime ? p->mime : "");
        } else if (IS("audio")) {
            if (!p->audio || !tb_b64_stream(p->audio, f)) {
                snprintf(err, n, "cannot read the encoded audio");
                return false;
            }
        } else if (IS("data")) {
            write_data(f, p);
        } else {
            snprintf(err, n, "the page template has an unknown marker: %.*s", len > 40 ? 40 : (int)len, name);
            return false;
        }
#undef IS
        at = close + 2;
    }
    if (ferror(f)) {
        snprintf(err, n, "cannot write the page");
        return false;
    }
    return true;
}

bool tb_page_write(FILE *f, const tb_page *p, char *err, size_t n)
{
    return tb_page_write_template(f, tb_web_html, p, err, n);
}
