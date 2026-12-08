#include "util.h"

#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

float tb_db_to_gain(float db)
{
    if (!(db > TB_DB_OFF)) return 0.0f;
    return powf(10.0f, db / 20.0f);
}

float tb_gain_to_db(float gain)
{
    if (!(gain > 0.000001f)) return TB_DB_FLOOR;
    return 20.0f * log10f(gain);
}

bool tb_copy(char *dst, size_t n, const char *src)
{
    if (n == 0) return false;
    if (!src) {
        dst[0] = '\0';
        return false;
    }
    size_t len = strlen(src);
    bool fits = len < n;
    if (!fits) len = n - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
    return fits;
}

bool tb_streq(const char *a, const char *b)
{
    return a && b && strcmp(a, b) == 0;
}

bool tb_strcaseeq(const char *a, const char *b)
{
    return a && b && strcasecmp(a, b) == 0;
}

bool tb_glob(const char *pattern, const char *text)
{
    if (!pattern || !text) return false;
    const char *star = NULL, *back = NULL;
    while (*text) {
        if (*pattern == '*') {
            star = pattern++;
            back = text;
        } else if (*pattern == '?' || *pattern == *text) {
            pattern++;
            text++;
        } else if (star) {
            pattern = star + 1;
            text = ++back;
        } else {
            return false;
        }
    }
    while (*pattern == '*') pattern++;
    return *pattern == '\0';
}

/* the next item of a comma list, trimmed: its start and length; NULL at the end */
static const char *next_item(const char **cursor, size_t *len)
{
    const char *p = *cursor;
    while (p && *p) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ',') p++;
        const char *end = p;
        while (end > start && end[-1] == ' ') end--;
        *cursor = p;
        if (end > start) {
            *len = (size_t)(end - start);
            return start;
        }
    }
    *cursor = p;
    return NULL;
}

bool tb_list_has(const char *csv, const char *item)
{
    if (!csv || !item || !*item) return false;
    size_t want = strlen(item), len = 0;
    const char *cur = csv, *it;
    while ((it = next_item(&cur, &len)) != NULL)
        if (len == want && memcmp(it, item, len) == 0) return true;
    return false;
}

bool tb_list_glob(const char *csv_patterns, const char *text)
{
    if (!csv_patterns || !text || !*text) return false;
    size_t len = 0;
    const char *cur = csv_patterns, *it;
    char pat[128];
    while ((it = next_item(&cur, &len)) != NULL) {
        if (len >= sizeof pat) continue;
        memcpy(pat, it, len);
        pat[len] = '\0';
        if (tb_glob(pat, text)) return true;
    }
    return false;
}

bool tb_list_set(char *csv, size_t n, const char *item, bool present)
{
    if (!csv || !item || !*item || strchr(item, ',')) return false;
    char out[TB_PATH];
    tb_buf b;
    tb_buf_init(&b, out, sizeof out);
    size_t want = strlen(item), len = 0;
    const char *cur = csv, *it;
    bool seen = false;
    while ((it = next_item(&cur, &len)) != NULL) {
        bool same = len == want && memcmp(it, item, len) == 0;
        if (same && (!present || seen)) continue;
        if (same) seen = true;
        if (b.len) tb_buf_add(&b, ",");
        tb_buf_addf(&b, "%.*s", (int)len, it);
    }
    if (present && !seen) {
        if (b.len) tb_buf_add(&b, ",");
        tb_buf_add(&b, item);
    }
    if (b.overflow || b.len >= n) return false;
    memcpy(csv, out, b.len + 1);
    return true;
}

void tb_buf_init(tb_buf *b, char *storage, size_t cap)
{
    b->s = storage;
    b->cap = cap;
    b->len = 0;
    b->overflow = cap == 0;
    if (cap) storage[0] = '\0';
}

void tb_buf_add(tb_buf *b, const char *text)
{
    if (!text || b->overflow) return;
    size_t n = strlen(text);
    if (b->len + n + 1 > b->cap) {
        b->overflow = true;
        return;
    }
    memcpy(b->s + b->len, text, n + 1);
    b->len += n;
}

void tb_buf_addf(tb_buf *b, const char *fmt, ...)
{
    if (b->overflow) return;
    va_list ap;
    va_start(ap, fmt);
    size_t room = b->cap - b->len;
    int n = vsnprintf(b->s + b->len, room, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= room) {
        b->s[b->len] = '\0';
        b->overflow = true;
        return;
    }
    b->len += (size_t)n;
}

void tb_buf_json(tb_buf *b, const char *text)
{
    tb_buf_add(b, "\"");
    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
        char one[8];
        if (*p == '"' || *p == '\\') {
            snprintf(one, sizeof one, "\\%c", *p);
        } else if (*p == '\n') {
            snprintf(one, sizeof one, "\\n");
        } else if (*p == '\t') {
            snprintf(one, sizeof one, "\\t");
        } else if (*p < 0x20 || *p == 0x7f) {
            snprintf(one, sizeof one, "\\u%04x", (unsigned)*p);
        } else {
            one[0] = (char)*p;
            one[1] = '\0';
        }
        tb_buf_add(b, one);
    }
    tb_buf_add(b, "\"");
}

/* the value of a top-level key: the position right after `"key":` (depth 1 only, strings skipped properly) */
static const char *json_value(const char *json, const char *key)
{
    if (!json || !key) return NULL;
    size_t klen = strlen(key);
    int depth = 0;
    for (const char *p = json; *p; p++) {
        if (*p == '"') {
            const char *start = p + 1;
            const char *q = start;
            while (*q && *q != '"') {
                if (*q == '\\' && q[1]) q++;
                q++;
            }
            if (!*q) return NULL;
            if (depth == 1 && (size_t)(q - start) == klen && memcmp(start, key, klen) == 0) {
                const char *v = q + 1;
                while (*v == ' ') v++;
                if (*v == ':') {
                    v++;
                    while (*v == ' ') v++;
                    return v;
                }
            }
            p = q;
        } else if (*p == '{' || *p == '[') {
            depth++;
        } else if (*p == '}' || *p == ']') {
            depth--;
        }
    }
    return NULL;
}

bool tb_json_str(const char *json, const char *key, char *out, size_t n)
{
    const char *v = json_value(json, key);
    if (n == 0) return false;
    out[0] = '\0';
    if (!v || *v != '"') return false;
    size_t len = 0;
    for (v++; *v && *v != '"'; v++) {
        char c = *v;
        if (c == '\\' && v[1]) {
            v++;
            if (*v == 'n') {
                c = '\n';
            } else if (*v == 't') {
                c = '\t';
            } else if (*v == 'u') {
                unsigned code = 0;
                if (sscanf(v + 1, "%4x", &code) != 1) return false;
                v += 4;
                c = code < 0x80 ? (char)code : '?';
            } else {
                c = *v;
            }
        }
        if (len + 1 >= n) return false;
        out[len++] = c;
    }
    out[len] = '\0';
    return *v == '"';
}

bool tb_json_num(const char *json, const char *key, double *out)
{
    const char *v = json_value(json, key);
    if (!v || !((*v >= '0' && *v <= '9') || *v == '-')) return false;
    char *end = NULL;
    double d = strtod(v, &end);
    if (end == v || !isfinite(d)) return false;
    *out = d;
    return true;
}

bool tb_json_bool(const char *json, const char *key, bool *out)
{
    const char *v = json_value(json, key);
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(v, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

void tb_clock(double seconds, char *out, size_t n)
{
    if (!(seconds >= 0.0)) seconds = 0.0;
    if (seconds > 359999.0) seconds = 359999.0;
    long t = (long)seconds;
    if (t >= 3600)
        snprintf(out, n, "%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60);
    else
        snprintf(out, n, "%ld:%02ld", t / 60, t % 60);
}

bool tb_clock_parse(const char *s, double *out)
{
    double total = 0.0;
    int parts = 0;
    while (true) {
        /* digits only (and one '.' in the last field): strtod would also take signs, "inf", exponents, hex */
        size_t digits = strspn(s, "0123456789");
        if (digits == 0) return false;
        const char *end = s + digits;
        if (*end == '.') {
            end++;
            end += strspn(end, "0123456789");
        }
        if (*end != '\0' && *end != ':') return false;
        bool last = *end == '\0';
        char field[32];
        size_t len = (size_t)(end - s);
        if (len >= sizeof field) return false;
        memcpy(field, s, len);
        field[len] = '\0';
        if (!last && strchr(field, '.')) return false; /* a fraction only on the seconds */
        double v = strtod(field, NULL);
        if (parts > 0 && v >= 60.0) return false;
        total = total * 60.0 + v;
        if (++parts > 3) return false;
        if (last) break;
        s = end + 1;
    }
    *out = total;
    return true;
}

bool tb_proc_stat(pid_t pid, char *comm, size_t n, char *state, unsigned long long *start)
{
    char path[64], buf[1024];
    if (pid <= 0 || n == 0) return false;
    snprintf(path, sizeof path, "/proc/%ld/stat", (long)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t got = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (got <= 0) return false;
    buf[got] = '\0';
    /* "PID (NAME) S ...": the name may hold anything, parentheses and spaces too; it ends at the last ')' */
    const char *open_ = strchr(buf, '('), *close_ = strrchr(buf, ')');
    if (!open_ || !close_ || close_ < open_ || close_[1] != ' ' || !close_[2]) return false;
    size_t len = (size_t)(close_ - open_ - 1);
    if (len >= n) len = n - 1;
    memcpy(comm, open_ + 1, len);
    comm[len] = '\0';
    const char *p = close_ + 2;
    *state = *p;
    for (int field = 3; field < 22; field++) { /* the start time is the 22nd field */
        p = strchr(p, ' ');
        if (!p) return false;
        p++;
    }
    char *end;
    *start = strtoull(p, &end, 10);
    return end != p;
}

bool tb_proc_same(pid_t pid, unsigned long long start)
{
    char comm[64], state;
    unsigned long long now_start;
    if (pid <= 0 || kill(pid, 0) != 0 || !tb_proc_stat(pid, comm, sizeof comm, &state, &now_start)) return false;
    return state != 'Z' && state != 'X' && state != 'x' && now_start == start;
}
