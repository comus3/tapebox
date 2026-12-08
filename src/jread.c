#include "jread.h"

#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64

void tb_jr_open(tb_jr *j, const char *text, size_t len)
{
    j->at = text;
    j->end = text + len;
    j->bad = text == NULL;
}

static void spaces(tb_jr *j)
{
    while (j->at < j->end && (*j->at == ' ' || *j->at == '\t' || *j->at == '\n' || *j->at == '\r')) j->at++;
}

static bool fail(tb_jr *j)
{
    j->bad = true;
    return false;
}

bool tb_jr_enter(tb_jr *j, char open)
{
    if (j->bad) return false;
    spaces(j);
    if (j->at >= j->end || *j->at != open) return fail(j);
    j->at++;
    return true;
}

static int hex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* four hex digits at the cursor */
static bool unit(tb_jr *j, unsigned *out)
{
    if (j->end - j->at < 4) return false;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex(j->at[i]);
        if (h < 0) return false;
        v = v * 16 + (unsigned)h;
    }
    j->at += 4;
    *out = v;
    return true;
}

static size_t utf8(unsigned cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

/* One string. With out: at most n - 1 bytes are kept (whole characters), terminated. Returns the
 * length the whole string has, or -1 when the text is wrong. */
static long string(tb_jr *j, char *out, size_t n)
{
    spaces(j);
    if (j->at >= j->end || *j->at != '"') return -1;
    j->at++;
    size_t len = 0, kept = 0;
    bool full = false;
    while (j->at < j->end && *j->at != '"') {
        char piece[4];
        size_t size = 1;
        unsigned char c = (unsigned char)*j->at++;
        if (c < 0x20) return -1;
        piece[0] = (char)c;
        if (c == '\\') {
            if (j->at >= j->end) return -1;
            char e = *j->at++;
            switch (e) {
            case '"': case '\\': case '/': piece[0] = e; break;
            case 'b': piece[0] = '\b'; break;
            case 'f': piece[0] = '\f'; break;
            case 'n': piece[0] = '\n'; break;
            case 'r': piece[0] = '\r'; break;
            case 't': piece[0] = '\t'; break;
            case 'u': {
                unsigned cp = 0, low = 0;
                if (!unit(j, &cp)) return -1;
                if (cp >= 0xd800 && cp < 0xdc00) { /* the first half of a pair */
                    if (j->end - j->at < 2 || j->at[0] != '\\' || j->at[1] != 'u') return -1;
                    j->at += 2;
                    if (!unit(j, &low) || low < 0xdc00 || low > 0xdfff) return -1;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                } else if (cp >= 0xdc00 && cp < 0xe000) {
                    return -1;
                }
                if (cp == 0) cp = 0xfffd; /* a zero would end the text early */
                size = utf8(cp, piece);
                break;
            }
            default: return -1;
            }
        } else if (c >= 0x80) {
            /* a character of several bytes: taken whole, so a cut never splits one */
            size = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
            for (size_t i = 1; i < size; i++) {
                if (j->at >= j->end || ((unsigned char)*j->at & 0xc0) != 0x80) return -1;
                piece[i] = *j->at++;
            }
            if (size == 1) return -1; /* a continuation byte alone */
        }
        len += size;
        if (out && !full) {
            if (kept + size < n) {
                memcpy(out + kept, piece, size);
                kept += size;
            } else {
                full = true;
            }
        }
    }
    if (j->at >= j->end) return -1;
    j->at++;
    if (out && n > 0) out[kept] = '\0';
    return (long)len;
}

bool tb_jr_copy(tb_jr *j, char *out, size_t n)
{
    if (n > 0) out[0] = '\0';
    if (j->bad) return false;
    return string(j, out, n) >= 0 ? true : fail(j);
}

bool tb_jr_text(tb_jr *j, char **out)
{
    *out = NULL;
    if (j->bad) return false;
    const char *from = j->at;
    long len = string(j, NULL, 0);
    if (len < 0) return fail(j);
    char *text = malloc((size_t)len + 1);
    if (!text) return fail(j);
    j->at = from;
    (void)string(j, text, (size_t)len + 1);
    *out = text;
    return true;
}

bool tb_jr_key(tb_jr *j, char *key, size_t n)
{
    if (j->bad) return false;
    spaces(j);
    if (j->at < j->end && *j->at == ',') {
        j->at++;
        spaces(j);
    }
    if (j->at < j->end && *j->at == '}') {
        j->at++;
        return false;
    }
    if (string(j, key, n) < 0) return fail(j);
    spaces(j);
    if (j->at >= j->end || *j->at != ':') return fail(j);
    j->at++;
    return true;
}

bool tb_jr_item(tb_jr *j)
{
    if (j->bad) return false;
    spaces(j);
    if (j->at < j->end && *j->at == ',') {
        j->at++;
        spaces(j);
    }
    if (j->at >= j->end) return fail(j);
    if (*j->at == ']') {
        j->at++;
        return false;
    }
    return true;
}

bool tb_jr_number(tb_jr *j, double *out)
{
    if (j->bad) return false;
    spaces(j);
    /* strtod wants a terminated text and reads more than JSON allows: copy the number's own characters */
    char text[48];
    size_t n = 0;
    while (j->at + n < j->end && n < sizeof text - 1 && strchr("+-0123456789.eE", j->at[n]) != NULL) {
        text[n] = j->at[n];
        n++;
    }
    text[n] = '\0';
    char *stop = NULL;
    double v = strtod(text, &stop);
    if (n == 0 || stop != text + n) return fail(j);
    j->at += n;
    *out = v;
    return true;
}

bool tb_jr_bool(tb_jr *j, bool *out)
{
    if (j->bad) return false;
    spaces(j);
    if (j->end - j->at >= 4 && memcmp(j->at, "true", 4) == 0) {
        j->at += 4;
        *out = true;
        return true;
    }
    if (j->end - j->at >= 5 && memcmp(j->at, "false", 5) == 0) {
        j->at += 5;
        *out = false;
        return true;
    }
    return fail(j);
}

static bool skip(tb_jr *j, int depth)
{
    spaces(j);
    if (j->at >= j->end || depth > MAX_DEPTH) return false;
    char c = *j->at;
    if (c == '"') return string(j, NULL, 0) >= 0;
    if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        j->at++;
        for (;;) {
            spaces(j);
            if (j->at >= j->end) return false;
            if (*j->at == close) {
                j->at++;
                return true;
            }
            if (*j->at == ',') {
                j->at++;
                continue;
            }
            if (c == '{') {
                if (string(j, NULL, 0) < 0) return false;
                spaces(j);
                if (j->at >= j->end || *j->at != ':') return false;
                j->at++;
            }
            if (!skip(j, depth + 1)) return false;
        }
    }
    static const char *const words[] = {"true", "false", "null"};
    for (size_t i = 0; i < 3; i++) {
        size_t len = strlen(words[i]);
        if ((size_t)(j->end - j->at) >= len && memcmp(j->at, words[i], len) == 0) {
            j->at += len;
            return true;
        }
    }
    double ignored;
    return tb_jr_number(j, &ignored);
}

bool tb_jr_skip(tb_jr *j)
{
    if (j->bad) return false;
    return skip(j, 0) ? true : fail(j);
}

bool tb_jr_done(tb_jr *j)
{
    if (j->bad) return false;
    spaces(j);
    return j->at == j->end;
}
