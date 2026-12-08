#include "names.h"

#include <stdio.h>
#include <string.h>

void tb_name_clean(const char *in, char *out, size_t n)
{
    size_t len = 0;
    if (n == 0) return;
    size_t cap = n - 1 < 120 ? n - 1 : 120;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p && len < cap; p++) {
        unsigned char c = *p;
        if (c < 0x20 || c == 0x7f) continue;
        if (c == '/') c = '-';
        if (len == 0 && (c == ' ' || c == '.')) continue;
        out[len++] = (char)c;
    }
    /* the cut may have split a UTF-8 character: drop its first bytes too */
    size_t tail = 0;
    while (tail < 3 && tail < len && ((unsigned char)out[len - 1 - tail] & 0xc0) == 0x80) tail++;
    if (tail < len) {
        unsigned char lead = (unsigned char)out[len - 1 - tail];
        size_t need = lead >= 0xf0 ? 3 : lead >= 0xe0 ? 2 : lead >= 0xc0 ? 1 : 0;
        if (need != tail) len -= lead >= 0xc0 ? tail + 1 : tail;
    } else {
        len = 0;
    }
    while (len > 0 && (out[len - 1] == ' ' || out[len - 1] == '.')) len--;
    out[len] = '\0';
}

bool tb_name_plan(const char *folder, const char *name, const struct tm *when, enum tb_format format, bool stems,
                  bool (*taken)(const char *path, void *ud), void *ud, tb_file_plan *out)
{
    char base[160];
    memset(out, 0, sizeof *out);
    out->format = format;
    tb_name_clean(name, base, sizeof base);
    if (!base[0])
        snprintf(base, sizeof base, "Recording %04d-%02d-%02d %02d.%02d.%02d", when->tm_year + 1900, when->tm_mon + 1,
                 when->tm_mday, when->tm_hour, when->tm_min, when->tm_sec);
    const char *ext = tb_format_name(format);
    for (int n = 1; n < 100; n++) {
        char stemmed[200];
        if (n == 1)
            snprintf(stemmed, sizeof stemmed, "%s", base);
        else
            snprintf(stemmed, sizeof stemmed, "%s (%d)", base, n);
        if (snprintf(out->path, sizeof out->path, "%s/%s.%s", folder, stemmed, ext) >= (int)sizeof out->path) return false;
        bool busy = taken && taken(out->path, ud);
        for (int ch = 0; ch < TB_NCH; ch++) {
            out->stem[ch][0] = '\0';
            if (!stems) continue;
            if (snprintf(out->stem[ch], sizeof out->stem[ch], "%s/%s (%s).%s", folder, stemmed, tb_channel_title(ch), ext) >=
                (int)sizeof out->stem[ch])
                return false;
            if (taken && taken(out->stem[ch], ud)) busy = true;
        }
        if (!busy) return true;
    }
    return false;
}
