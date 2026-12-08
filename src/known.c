#include "known.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "jread.h"
#include "paths.h"
#include "util.h"

#define MAX_FILE (64u << 20)

void tb_known_path(char *out, size_t n)
{
    const char *own = getenv("TAPEBOX_VOICES"), *data = getenv("XDG_DATA_HOME");
    if (own && own[0] == '/')
        snprintf(out, n, "%s", own);
    else if (data && data[0] == '/')
        snprintf(out, n, "%s/tapebox/voices.json", data);
    else
        snprintf(out, n, "%s/.local/share/tapebox/voices.json", tb_home());
}

void tb_known_free(tb_knowns *k)
{
    free(k->list);
    memset(k, 0, sizeof *k);
}

static tb_known *slot(tb_knowns *k)
{
    if (k->n >= TB_KNOWN_MAX) return NULL;
    if (k->n == k->cap) {
        size_t cap = k->cap ? k->cap * 2 : 8;
        tb_known *grown = realloc(k->list, cap * sizeof *grown);
        if (!grown) return NULL;
        k->list = grown;
        k->cap = cap;
    }
    tb_known *one = &k->list[k->n];
    memset(one, 0, sizeof *one);
    return one;
}

/* to length 1; false when there is nothing to point anywhere */
static bool unit(float *v, size_t dim)
{
    double sum = 0.0;
    for (size_t i = 0; i < dim; i++) sum += (double)v[i] * (double)v[i];
    if (!(sum > 1e-12) || !isfinite(sum)) return false;
    float scale = (float)(1.0 / sqrt(sum));
    for (size_t i = 0; i < dim; i++) v[i] *= scale;
    return true;
}

static tb_known *by_name(const tb_knowns *k, const char *name)
{
    for (size_t i = 0; i < k->n; i++)
        if (tb_streq(k->list[i].name, name)) return &k->list[i];
    return NULL;
}

bool tb_known_remember(tb_knowns *k, const char *name, const float *voice, size_t dim, double seconds)
{
    if (!name || !name[0] || !voice || dim == 0 || dim > TB_KNOWN_DIM) return false;
    if (!(seconds > 0.0)) seconds = 1.0;
    tb_known *one = by_name(k, name);
    if (one && one->dim == dim) {
        float old = (float)one->seconds, add = (float)seconds;
        float mixed[TB_KNOWN_DIM];
        for (size_t i = 0; i < dim; i++) mixed[i] = old * one->voice[i] + add * voice[i];
        if (!unit(mixed, dim)) return false;
        memcpy(one->voice, mixed, dim * sizeof(float));
        one->seconds += seconds;
        return true;
    }
    float fresh[TB_KNOWN_DIM];
    memcpy(fresh, voice, dim * sizeof(float));
    if (!unit(fresh, dim)) return false;
    if (!one) {
        one = slot(k);
        if (!one) return false;
        k->n++;
    }
    tb_copy(one->name, sizeof one->name, name);
    one->dim = dim;
    one->seconds = seconds;
    memset(one->voice, 0, sizeof one->voice);
    memcpy(one->voice, fresh, dim * sizeof(float));
    return true;
}

bool tb_known_forget(tb_knowns *k, const char *name)
{
    tb_known *one = by_name(k, name);
    if (!one) return false;
    size_t at = (size_t)(one - k->list);
    memmove(one, one + 1, (k->n - at - 1) * sizeof *one);
    k->n--;
    return true;
}

int tb_known_match(const tb_knowns *k, const float *voice, size_t dim, float *alike)
{
    int best = -1;
    float first = -2.0f, second = -2.0f;
    for (size_t i = 0; i < k->n; i++) {
        if (k->list[i].dim != dim) continue;
        float s = 0.0f;
        for (size_t d = 0; d < dim; d++) s += k->list[i].voice[d] * voice[d];
        if (s > first) {
            second = first;
            first = s;
            best = (int)i;
        } else if (s > second) {
            second = s;
        }
    }
    if (alike) *alike = best >= 0 ? first : 0.0f;
    return best >= 0 && first >= TB_KNOWN_ALIKE && first - second >= TB_KNOWN_CLEAR ? best : -1;
}

bool tb_known_save(const tb_knowns *k, const char *path, char *err, size_t errlen)
{
    char part[TB_PATH], dir[TB_PATH];
    if (snprintf(part, sizeof part, "%s.part", path) >= (int)sizeof part || !tb_copy(dir, sizeof dir, path)) {
        snprintf(err, errlen, "that path is too long");
        return false;
    }
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = '\0';
        (void)tb_mkdirs(dir, 0700);
    }
    /* what a voice sounds like is nobody else's business: the owner alone reads this file */
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!f) {
        snprintf(err, errlen, "%s: %s", part, strerror(errno));
        if (fd >= 0) close(fd);
        return false;
    }
    fputs("{\"tapebox_voices\":1,\n\"voices\":[", f);
    for (size_t i = 0; i < k->n; i++) {
        const tb_known *one = &k->list[i];
        char name[sizeof one->name * 6 + 3];
        tb_buf b;
        tb_buf_init(&b, name, sizeof name);
        tb_buf_json(&b, one->name);
        fprintf(f, "%s\n{\"name\":%s,\"seconds\":%.1f,\"voice\":[", i ? "," : "", name, one->seconds);
        for (size_t d = 0; d < one->dim; d++) fprintf(f, d ? ",%.5f" : "%.5f", (double)one->voice[d]);
        fputs("]}", f);
    }
    fputs("\n]}\n", f);
    bool ok = fflush(f) == 0 && !ferror(f);
    if (fclose(f) != 0) ok = false;
    if (ok && rename(part, path) != 0) ok = false;
    if (!ok) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        unlink(part);
    }
    return ok;
}

bool tb_known_load(tb_knowns *k, const char *path, char *err, size_t errlen)
{
    memset(k, 0, sizeof *k);
    FILE *f = fopen(path, "r");
    if (!f) {
        if (errno == ENOENT) return true;
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return false;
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
    fclose(f);
    bool ok = text != NULL, ours = false;
    tb_jr j;
    char key[32];
    double number = 0.0;
    if (ok) {
        tb_jr_open(&j, text, n);
        ok = tb_jr_enter(&j, '{');
    }
    while (ok && tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "tapebox_voices")) {
            ours = tb_jr_number(&j, &number) && number >= 1.0;
        } else if (tb_streq(key, "voices")) {
            ok = tb_jr_enter(&j, '[');
            while (ok && tb_jr_item(&j)) {
                tb_known one;
                memset(&one, 0, sizeof one);
                ok = tb_jr_enter(&j, '{');
                while (ok && tb_jr_key(&j, key, sizeof key)) {
                    if (tb_streq(key, "name")) {
                        tb_jr_copy(&j, one.name, sizeof one.name);
                    } else if (tb_streq(key, "seconds")) {
                        tb_jr_number(&j, &one.seconds);
                    } else if (tb_streq(key, "voice")) {
                        ok = tb_jr_enter(&j, '[');
                        while (ok && tb_jr_item(&j)) {
                            ok = tb_jr_number(&j, &number) && one.dim < TB_KNOWN_DIM;
                            if (ok) one.voice[one.dim++] = (float)number;
                        }
                    } else {
                        tb_jr_skip(&j);
                    }
                }
                ok = ok && !j.bad;
                /* an entry that says nothing (no name, no voice) is skipped, not an error */
                if (ok && one.name[0] && one.dim > 0 && unit(one.voice, one.dim) && !by_name(k, one.name)) {
                    tb_known *to = slot(k);
                    if (to) {
                        *to = one;
                        k->n++;
                    }
                }
            }
        } else {
            tb_jr_skip(&j);
        }
    }
    ok = ok && !j.bad && ours;
    free(text);
    if (!ok) {
        snprintf(err, errlen, "%s: not a list of voices this program wrote", path);
        tb_known_free(k);
    }
    return ok;
}
