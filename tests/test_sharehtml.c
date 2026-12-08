#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "sharehtml.h"
#include "shareweb.h"
#include "transcript.h"

/* what a writer put into a memory stream, NUL-terminated; the caller frees it */
typedef void (*text_fn)(FILE *, const char *);
static char *written(text_fn fn, const char *arg)
{
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    fn(f, arg);
    fclose(f);
    return buf;
}

static char *b64_of(const unsigned char *data, size_t n)
{
    FILE *in = tmpfile(); /* not fmemopen: its "w+" adds a NUL that a read gives back */
    if (!in) return NULL;
    if (n) fwrite(data, 1, n, in);
    rewind(in);
    char *buf = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&buf, &len);
    bool ok = out && tb_b64_stream(in, out);
    fclose(in);
    if (out) fclose(out);
    if (!ok) {
        free(buf);
        return NULL;
    }
    return buf;
}

static int b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* the test's own decoder: bytes written into out, their count returned; -1 on a bad character */
static long b64_decode(const char *s, unsigned char *out)
{
    size_t n = strlen(s);
    long o = 0;
    if (n % 4) return -1;
    for (size_t i = 0; i < n; i += 4) {
        int v[4];
        for (int k = 0; k < 4; k++) v[k] = s[i + (size_t)k] == '=' ? 0 : b64_val(s[i + (size_t)k]);
        if (v[0] < 0 || v[1] < 0 || v[2] < 0 || v[3] < 0) return -1;
        unsigned w = (unsigned)v[0] << 18 | (unsigned)v[1] << 12 | (unsigned)v[2] << 6 | (unsigned)v[3];
        out[o++] = (unsigned char)(w >> 16);
        if (s[i + 2] != '=') out[o++] = (unsigned char)(w >> 8);
        if (s[i + 3] != '=') out[o++] = (unsigned char)w;
    }
    return o;
}

static void test_b64(void)
{
    const char *in[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    const char *want[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; i++) {
        char *got = b64_of((const unsigned char *)in[i], strlen(in[i]));
        CHECK(got && strcmp(got, want[i]) == 0);
        free(got);
    }
    enum { BIG = 100000 };
    unsigned char *data = malloc(BIG), *back = malloc(BIG + 4);
    CHECK(data && back);
    if (!data || !back) {
        free(data);
        free(back);
        return;
    }
    for (size_t i = 0; i < BIG; i++) data[i] = (unsigned char)(i * 7 % 256);
    char *enc = b64_of(data, BIG);
    CHECK(enc && strlen(enc) == (BIG + 2) / 3 * 4 && !strchr(enc, '\n'));
    CHECK(enc && b64_decode(enc, back) == BIG && memcmp(data, back, BIG) == 0);
    free(enc);
    free(data);
    free(back);
}

static void fn_html(FILE *f, const char *s) { tb_html_text(f, s); }
static void fn_js(FILE *f, const char *s) { tb_js_string(f, s); }

static void test_escape(void)
{
    char *s = written(fn_html, "<a href=\"x\">&'");
    CHECK(s && strcmp(s, "&lt;a href=&quot;x&quot;&gt;&amp;&#39;") == 0);
    free(s);
    s = written(fn_html, "caf\xc3\xa9 \xff!");
    CHECK(s && strcmp(s, "caf\xc3\xa9 \xef\xbf\xbd!") == 0);
    free(s);
    s = written(fn_js, "</script>\xe2\x80\xa8\xff");
    CHECK(s && strcmp(s, "\"\\u003c/script\\u003e\\u2028\\ufffd\"") == 0);
    free(s);
    s = written(fn_js, "a\"b\\c\n\x01&\xe2\x80\xa9 \xc3\xa7");
    CHECK(s && strcmp(s, "\"a\\\"b\\\\c\\n\\u0001\\u0026\\u2029 \xc3\xa7\"") == 0);
    free(s);
}

static void test_wave(void)
{
    const float peaks[] = {0.0f, 0.5f, 1.0f};
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return;
    tb_wave_svg(f, peaks, 3);
    fclose(f);
    CHECK(strncmp(buf, "<svg class=\"wave\" viewBox=\"0 0 3 100\" preserveAspectRatio=\"none\"", 64) == 0);
    const char *p = strstr(buf, "<path");
    CHECK(p && !strstr(p + 1, "<path") && strstr(buf, "</svg>"));
    /* the loudest bar reaches from near the top to near the bottom, symmetric around 50 */
    CHECK(strstr(buf, "M2.15 2.0h.7v96.0h-.7z") != NULL);
    CHECK(!strstr(buf, "http"));
    free(buf);
}

static char *page(const char *tmpl, const tb_page *p, bool *ok, char *err, size_t n)
{
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    *ok = tmpl ? tb_page_write_template(f, tmpl, p, err, n) : tb_page_write(f, p, err, n);
    fclose(f);
    return buf;
}

static size_t count(const char *hay, const char *needle)
{
    size_t c = 0;
    for (const char *p = hay; (p = strstr(p, needle)); p++) c++;
    return c;
}

#define LINK "https://github.com/comus3/tapebox\""
#define CSP "http-equiv=\"Content-Security-Policy\""

static void test_page(void)
{
    tb_transcript tr;
    char err[512] = "";
    CHECK(tb_transcript_read_json(&tr, TB_TEST_DATA "/share/talk.transcript.json", err, sizeof err));
    const float peaks[] = {0.1f, 0.9f, 0.4f};
    const char audio[] = "OggS fake audio bytes";
    FILE *a = fmemopen((void *)(uintptr_t)audio, sizeof audio - 1, "r");
    if (!a) return;
    tb_page p = {.title = "<script>", .date = "2026-12-08 14:03", .language = "English", .seconds = 19.5,
                 .tr = &tr, .peaks = peaks, .npeaks = 3, .mime = "audio/ogg; codecs=opus", .audio = a};
    bool ok = false;
    char *html = page(NULL, &p, &ok, err, sizeof err);
    fclose(a);
    CHECK(ok && html);
    if (html) {
        CHECK(count(html, "<script type=\"application/json\" id=\"tb-data\">") == 1);
        CHECK(!strstr(html, "{{tb:"));
        CHECK(!strstr(html, "</script><b>"));
        const char *t = strstr(html, "<title>");
        CHECK(t && strncmp(t, "<title>&lt;script&gt;</title>", 29) == 0);
        CHECK(strstr(html, "<h1>&lt;script&gt;</h1>") != NULL);
        char *b64 = b64_of((const unsigned char *)audio, sizeof audio - 1);
        char want[256];
        snprintf(want, sizeof want, "<script type=\"application/octet-stream\" id=\"tb-audio\">%s</script>", b64 ? b64 : "?");
        CHECK(strstr(html, want) != NULL);
        free(b64);
        /* the only URL is the project's link; the other "http" is the CSP's own attribute name */
        for (const char *h = html; (h = strstr(h, "http")); h++)
            CHECK(strncmp(h, LINK, strlen(LINK)) == 0 || strncmp(h, CSP, strlen(CSP)) == 0);
        CHECK(count(html, "http-equiv") == 1 && count(html, "https://") == 1);
        CHECK(strstr(html, "\"lines\":[{\"s\":0.500,\"e\":2.000,\"k\":0,\"t\":\"Hello, this is a test.\"}") != NULL);
        CHECK(strstr(html, "{\"name\":\"\\u003cscript\\u003ealert(1)\\u003c/script\\u003e\"}") != NULL);
        CHECK(strstr(html, "\"colors\":[\"#be78ff\",\"#ff6ec8\",\"#78dcff\",\"#f08c19\",\"#7ee0a0\",\"#ffd166\",\"#6f8fc4\",\"#e6a0ff\"]"));
        CHECK(strstr(html, "\"seconds\":19.500,") && strstr(html, "\"language\":\"English\""));
        CHECK(strstr(html, "Content-Security-Policy") && strstr(html, "default-src 'none'") && strstr(html, "media-src blob:;"));
        CHECK(strstr(html, "data-mime=\"audio/ogg; codecs=opus\"") && !strstr(html, "data:"));
    }
    free(html);

    /* no transcript: empty lists, still a page */
    a = fmemopen((void *)(uintptr_t)audio, sizeof audio - 1, "r");
    if (!a) return;
    p.audio = a;
    p.tr = NULL;
    p.title = "bare";
    html = page(NULL, &p, &ok, err, sizeof err);
    fclose(a);
    CHECK(ok && html && strstr(html, "\"speakers\":[],\"lines\":[]"));
    free(html);

    /* a length that is not a number never reaches the JSON */
    a = fmemopen((void *)(uintptr_t)audio, sizeof audio - 1, "r");
    if (!a) return;
    p.audio = a;
    p.seconds = (double)INFINITY;
    html = page(NULL, &p, &ok, err, sizeof err);
    fclose(a);
    CHECK(ok && html && strstr(html, "\"seconds\":0.000,") && !strstr(html, "\"seconds\":inf"));
    free(html);
    p.seconds = 19.5;

    /* a marker nobody knows */
    a = fmemopen((void *)(uintptr_t)audio, sizeof audio - 1, "r");
    if (!a) return;
    p.audio = a;
    err[0] = '\0';
    html = page("<p>{{tb:title}} {{tb:nope}}</p>", &p, &ok, err, sizeof err);
    fclose(a);
    CHECK(!ok && strstr(err, "nope"));
    free(html);
    tb_transcript_free(&tr);
}

int main(void)
{
    CHECK(strlen(tb_web_html) > 100 && strlen(tb_web_css) > 100 && strlen(tb_web_js) > 100);
    /* the player's own files go into the page raw: none of them may close the element it sits in */
    CHECK(!strcasestr(tb_web_js, "</script") && !strstr(tb_web_js, "<!--") && !strcasestr(tb_web_css, "</style"));
    CHECK(strcmp(tb_speaker_colors[0], "#be78ff") == 0 && strcmp(tb_speaker_colors[7], "#e6a0ff") == 0);
    test_b64();
    test_escape();
    test_wave();
    test_page();
    return check_result("test_sharehtml");
}
