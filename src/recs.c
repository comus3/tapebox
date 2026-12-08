#include "recs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "jread.h"

static const char *const EXTS[] = {"flac", "wav", "opus", "mp3", "ogg"};
/* the per-channel tags, in the engine's channel order: the other window's STEM_TAGS */
static const char *const TAGS[] = {" (Microphone)", " (Call)", " (Other sounds)"};
#define JSON_END ".transcript.json"
#define TEXT_END ".transcript.txt"

/* the dot of the extension in a file name; NULL when there is none */
static const char *dot_of(const char *name)
{
    const char *d = strrchr(name, '.');
    return d && d != name ? d : NULL;
}

static bool known_ext(const char *dot)
{
    for (size_t i = 0; i < TB_LEN(EXTS); i++)
        if (tb_strcaseeq(dot + 1, EXTS[i])) return true;
    return false;
}

/* the recording a per-channel name belongs to: its length, or 0 when the name is not one */
static size_t stem_owner_len(const char *name, size_t len)
{
    for (size_t i = 0; i < TB_LEN(TAGS); i++) {
        size_t t = strlen(TAGS[i]);
        if (len > t && strncmp(name + len - t, TAGS[i], t) == 0) return len - t;
    }
    return 0;
}

static const char *ext_in_path(const tb_rec *r)
{
    const char *slash = strrchr(r->path, '/');
    const char *d = dot_of(slash ? slash + 1 : r->path);
    return d ? d + 1 : "";
}

bool tb_recs_init(tb_recs *r)
{
    r->n = 0;
    r->items = malloc(sizeof(tb_rec) * TB_REC_MAX);
    return r->items != NULL;
}

void tb_recs_free(tb_recs *r)
{
    free(r->items);
    r->items = NULL;
    r->n = 0;
}

static int by_name_ext(const void *a, const void *b)
{
    const tb_rec *x = *(tb_rec *const *)a, *y = *(tb_rec *const *)b;
    int c = strcmp(x->name, y->name);
    return c ? c : strcmp(ext_in_path(x), ext_in_path(y));
}

static int by_newest(const void *a, const void *b)
{
    const tb_rec *x = *(tb_rec *const *)a, *y = *(tb_rec *const *)b;
    if (x->mtime != y->mtime) return x->mtime > y->mtime ? -1 : 1;
    return by_name_ext(a, b);
}

/* the item (name of `len` bytes, extension) in the name-sorted pointers, or NULL */
static tb_rec *find_owner(tb_rec **ptr, int n, const char *name, size_t len, const char *ext)
{
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        const tb_rec *m = ptr[mid];
        int c = strncmp(m->name, name, len);
        if (c == 0 && m->name[len] != '\0') c = 1;
        if (c == 0) c = strcmp(ext_in_path(m), ext);
        if (c == 0) return ptr[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

/* does NAME.transcript.json belong to this recording? A transcript made from NAME.flac must not show on
 * its copy NAME.mp3: when the name is shared by several files, the transcript says which one it is for */
static bool transcript_is_for(const char *json_path, const char *file_name)
{
    char text[4096], key[32], made_from[256] = "";
    FILE *f = fopen(json_path, "re");
    if (!f) return false;
    size_t len = fread(text, 1, sizeof text, f);
    fclose(f);
    tb_jr j;
    tb_jr_open(&j, text, len);
    if (!tb_jr_enter(&j, '{')) return false;
    while (tb_jr_key(&j, key, sizeof key)) {
        if (tb_streq(key, "recording")) {
            if (!tb_jr_copy(&j, made_from, sizeof made_from)) return false;
            return tb_streq(made_from, file_name);
        }
        if (!tb_jr_skip(&j)) return false;
    }
    return false;
}

/* is NAME.EXT (as written: base `len` bytes of `name`, then `ext`) before the item in the list order
 * (newest first, then name, then extension)? */
static bool comes_before(double mtime, const char *name, size_t len, const char *ext, const tb_rec *o)
{
    if (mtime != o->mtime) return mtime > o->mtime;
    int c = strncmp(name, o->name, len);
    if (c == 0 && o->name[len] != '\0') c = -1;
    if (c == 0 && name[len] != '\0') c = 1;
    if (c == 0) c = strcmp(ext, ext_in_path(o));
    return c < 0;
}

/* where the next recording goes: a free place, or the last one of the list when this comes before it
 * (a recording and its per-channel files live in one item, so they are dropped together); NULL: too old */
static tb_rec *slot_for(tb_recs *r, double mtime, const char *name, size_t len, const char *ext)
{
    if (r->n < TB_REC_MAX) return &r->items[r->n++];
    tb_rec *last = &r->items[0];
    for (int i = 1; i < r->n; i++)
        if (comes_before(last->mtime, last->name, strlen(last->name), ext_in_path(last), &r->items[i])) last = &r->items[i];
    return comes_before(mtime, name, len, ext, last) ? last : NULL;
}

typedef struct {
    int dfd;
    const char *folder, *sep;
    char skip[4][TB_PATH];
    int nskip;
} scan_ctx;

/* the file as a candidate: a known extension, not hidden, a regular file, not the one being written */
static bool candidate(const scan_ctx *c, const struct dirent *e, struct stat *st, char *path)
{
    const char *name = e->d_name, *dot = dot_of(name);
    if (name[0] == '.' || !dot || !known_ext(dot) || e->d_type == DT_DIR) return false;
    int pl = snprintf(path, TB_PATH, "%s%s%s", c->folder, c->sep, name);
    if (pl < 0 || pl >= TB_PATH) return false;
    for (int i = 0; i < c->nskip; i++)
        if (tb_streq(c->skip[i], path)) return false;
    return fstatat(c->dfd, name, st, 0) == 0 && S_ISREG(st->st_mode);
}

static bool owner_exists(const scan_ctx *c, const char *name, size_t olen, const char *dot)
{
    char owner[256 + 8], path[TB_PATH];
    struct stat st;
    if (snprintf(owner, sizeof owner, "%.*s%s", (int)olen, name, dot) >= (int)sizeof owner) return false;
    if (snprintf(path, sizeof path, "%s%s%s", c->folder, c->sep, owner) >= (int)sizeof path) return false;
    for (int i = 0; i < c->nskip; i++)
        if (tb_streq(c->skip[i], path)) return false;
    return fstatat(c->dfd, owner, &st, 0) == 0 && S_ISREG(st.st_mode);
}

/* pass 1: the files that are no per-channel file; pass 3: the per-channel files whose recording is not
 * there (they stand alone). Pass 2 (hanging the rest on their recording) is in the caller. */
static void collect(tb_recs *r, DIR *d, const scan_ctx *c, bool channel_files)
{
    struct dirent *e;
    rewinddir(d);
    while ((e = readdir(d)) != NULL) {
        struct stat st;
        char path[TB_PATH];
        if (!candidate(c, e, &st, path)) continue;
        const char *dot = dot_of(e->d_name);
        size_t base = (size_t)(dot - e->d_name), ol = stem_owner_len(e->d_name, base);
        if ((ol != 0) != channel_files || (ol && owner_exists(c, e->d_name, ol, dot))) continue;
        double mtime = (double)st.st_mtim.tv_sec + (double)st.st_mtim.tv_nsec / 1e9;
        tb_rec *it = slot_for(r, mtime, e->d_name, base, dot + 1);
        if (!it) continue;
        tb_copy(it->path, sizeof it->path, path);
        snprintf(it->name, sizeof it->name, "%.*s", (int)base, e->d_name);
        tb_copy(it->ext, sizeof it->ext, dot + 1);
        for (char *ch = it->ext; *ch; ch++)
            if (*ch >= 'A' && *ch <= 'Z') *ch = (char)(*ch + 32);
        it->mtime = mtime;
        it->size = (long long)st.st_size;
        it->seconds = -1.0;
        it->stems = false;
        for (int i = 0; i < 3; i++) it->stem_path[i][0] = '\0';
        it->transcript[0] = '\0';
    }
}

/* keep the owner's per-channel files sorted by name */
static void hang(tb_rec *owner, const char *path)
{
    for (int s = 0; s < 3; s++) {
        if (owner->stem_path[s][0] && strcmp(path, owner->stem_path[s]) > 0) continue;
        for (int k = 2; k > s; k--) memcpy(owner->stem_path[k], owner->stem_path[k - 1], TB_PATH);
        tb_copy(owner->stem_path[s], TB_PATH, path);
        owner->stems = true;
        return;
    }
}

bool tb_recs_is_writing(const char *path, const char *writing)
{
    if (!path || !path[0] || !writing || !writing[0]) return false;
    if (tb_streq(path, writing)) return true;
    const char *dot = dot_of(strrchr(writing, '/') ? strrchr(writing, '/') : writing);
    size_t base = dot ? (size_t)(dot - writing) : strlen(writing);
    if (strncmp(path, writing, base) != 0) return false;
    for (size_t i = 0; i < TB_LEN(TAGS); i++) {
        size_t t = strlen(TAGS[i]);
        if (strncmp(path + base, TAGS[i], t) == 0 && tb_streq(path + base + t, dot ? dot : "")) return true;
    }
    return false;
}

int tb_recs_scan(tb_recs *r, const char *folder, const char *writing)
{
    DIR *d = opendir(folder);
    if (!d) return -1;
    scan_ctx c = {.dfd = dirfd(d), .folder = folder, .sep = "/", .nskip = 0};
    size_t flen = strlen(folder);
    if (flen > 0 && folder[flen - 1] == '/') c.sep = "";
    /* the files being written: the recording and its per-channel ones */
    if (writing && writing[0]) {
        tb_copy(c.skip[c.nskip++], TB_PATH, writing);
        const char *dot = dot_of(strrchr(writing, '/') ? strrchr(writing, '/') : writing);
        size_t base = dot ? (size_t)(dot - writing) : strlen(writing);
        for (size_t i = 0; i < TB_LEN(TAGS); i++)
            snprintf(c.skip[c.nskip++], TB_PATH, "%.*s%s%s", (int)base, writing, TAGS[i], dot ? dot : "");
    }
    r->n = 0;
    /* A recording and its per-channel files are one entry and share one fate: the table holds
     * TB_REC_MAX recordings, the oldest groups go first. Pass 1 takes the recordings, pass 2 hangs the
     * per-channel files on theirs (one whose recording was dropped is dropped with it), pass 3 lists
     * the per-channel files whose recording does not exist. */
    collect(r, d, &c, false);
    tb_rec *ptr[TB_REC_MAX];
    int n = r->n;
    for (int i = 0; i < n; i++) ptr[i] = &r->items[i];
    qsort(ptr, (size_t)n, sizeof ptr[0], by_name_ext);
    struct dirent *e;
    rewinddir(d);
    while ((e = readdir(d)) != NULL) {
        struct stat st;
        char path[TB_PATH];
        if (!candidate(&c, e, &st, path)) continue;
        size_t ol = stem_owner_len(e->d_name, (size_t)(dot_of(e->d_name) - e->d_name));
        tb_rec *owner = ol ? find_owner(ptr, n, e->d_name, ol, dot_of(e->d_name) + 1) : NULL;
        if (owner) hang(owner, path);
    }
    collect(r, d, &c, true);
    closedir(d);
    n = r->n;
    for (int i = 0; i < n; i++) ptr[i] = &r->items[i];
    qsort(ptr, (size_t)n, sizeof ptr[0], by_name_ext);

    /* transcripts: NAME.transcript.json; when NAME.flac and its copy NAME.mp3 are both there, the one
     * the transcript says it was made from */
    for (int i = 0; i < n; i++) {
        tb_rec *it = ptr[i];
        bool same = (i > 0 && tb_streq(ptr[i - 1]->name, it->name)) || (i + 1 < n && tb_streq(ptr[i + 1]->name, it->name));
        char json[TB_PATH];
        int jl = snprintf(json, sizeof json, "%s%s%s" JSON_END, folder, c.sep, it->name);
        struct stat st;
        if (jl < 0 || (size_t)jl >= sizeof json || stat(json, &st) != 0) continue;
        const char *slash = strrchr(it->path, '/');
        if (same && !transcript_is_for(json, slash ? slash + 1 : it->path)) continue;
        tb_copy(it->transcript, sizeof it->transcript, json);
    }

    /* newest first: the items are moved once, in place, along the cycles of the permutation */
    int perm[TB_REC_MAX];
    qsort(ptr, (size_t)n, sizeof ptr[0], by_newest);
    for (int i = 0; i < n; i++) perm[i] = (int)(ptr[i] - r->items);
    tb_rec tmp;
    for (int i = 0; i < n; i++) {
        if (perm[i] < 0 || perm[i] == i) continue;
        tmp = r->items[i];
        int j = i;
        for (;;) {
            int k = perm[j];
            perm[j] = -1;
            if (k == i) {
                r->items[j] = tmp;
                break;
            }
            r->items[j] = r->items[k];
            j = k;
        }
    }
    return n;
}

/* ---- planning ---------------------------------------------------------------------------------- */

static bool is_space(unsigned char c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* strip from both ends the bytes `pred` accepts */
static size_t trim_by(char *s, size_t len, bool (*pred)(unsigned char))
{
    size_t a = 0;
    while (a < len && pred((unsigned char)s[a])) a++;
    while (len > a && pred((unsigned char)s[len - 1])) len--;
    memmove(s, s + a, len - a);
    s[len - a] = '\0';
    return len - a;
}

static bool is_dot(unsigned char c)
{
    return c == '.';
}

/* the name as the other window tidies it: no control characters, '/' as '-', then spaces, dots and
 * spaces trimmed in three passes (its strip().strip(".").strip()): ". . x" ends as ". x" */
static void tidy_name(const char *in, char *out, size_t n)
{
    size_t len = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && len + 1 < n; p++) {
        if (*p < ' ' || *p == 0x7f) continue;
        out[len++] = *p == '/' ? '-' : (char)*p;
    }
    out[len] = '\0';
    len = trim_by(out, len, is_space);
    len = trim_by(out, len, is_dot);
    trim_by(out, len, is_space);
}

static bool lexists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0; /* a dangling link is a file in the way too */
}

static void folder_of(const char *path, char *out, size_t n)
{
    const char *slash = strrchr(path, '/');
    if (!slash) {
        tb_copy(out, n, ".");
        return;
    }
    snprintf(out, n, "%.*s", slash == path ? 1 : (int)(slash - path), path);
}

static bool add_move(tb_move *moves, int *nmoves, const char *from, const char *to)
{
    if (*nmoves >= TB_MOVE_MAX) return false;
    if (!tb_copy(moves[*nmoves].from, TB_PATH, from) || !tb_copy(moves[*nmoves].to, TB_PATH, to)) return false;
    (*nmoves)++;
    return true;
}

static bool refuse(char *why, size_t n, const char *text)
{
    tb_copy(why, n, text);
    return false;
}

bool tb_recs_rename_plan(const tb_rec *rec, const char *new_name, tb_move *moves, int *nmoves, char *why, size_t n)
{
    char name[512], folder[TB_PATH], from[TB_PATH], to[TB_PATH];
    *nmoves = 0;
    if (n) why[0] = '\0';
    tidy_name(new_name ? new_name : "", name, sizeof name);
    if (!name[0]) return refuse(why, n, "A name is needed.");
    if (strlen(name) > 120) return refuse(why, n, "That name is too long.");
    if (tb_streq(name, rec->name)) return true;
    folder_of(rec->path, folder, sizeof folder);
    const char *sep = tb_streq(folder, "/") ? "" : "/";
    bool ok = snprintf(to, sizeof to, "%s%s%s.%s", folder, sep, name, ext_in_path(rec)) < (int)sizeof to;
    ok = ok && add_move(moves, nmoves, rec->path, to);
    size_t nlen = strlen(rec->name);
    for (int i = 0; i < 3 && ok && rec->stem_path[i][0]; i++) {
        const char *slash = strrchr(rec->stem_path[i], '/');
        const char *file = slash ? slash + 1 : rec->stem_path[i];
        const char *dot = dot_of(file);
        size_t blen = dot ? (size_t)(dot - file) : strlen(file);
        if (blen < nlen) continue;
        ok = snprintf(to, sizeof to, "%s%s%s%.*s.%s", folder, sep, name, (int)(blen - nlen), file + nlen,
                      dot ? dot + 1 : "") < (int)sizeof to &&
             add_move(moves, nmoves, rec->stem_path[i], to);
    }
    static const char *const ends[] = {JSON_END, TEXT_END};
    for (size_t i = 0; i < TB_LEN(ends) && ok && rec->transcript[0]; i++) { /* only its own transcript goes along */
        ok = snprintf(from, sizeof from, "%s%s%s%s", folder, sep, rec->name, ends[i]) < (int)sizeof from;
        if (!ok || !lexists(from)) continue;
        ok = snprintf(to, sizeof to, "%s%s%s%s", folder, sep, name, ends[i]) < (int)sizeof to &&
             add_move(moves, nmoves, from, to);
    }
    if (!ok) {
        *nmoves = 0;
        return refuse(why, n, "That name is too long.");
    }
    for (int i = 0; i < *nmoves; i++)
        if (lexists(moves[i].to)) {
            const char *slash = strrchr(moves[i].to, '/');
            snprintf(why, n, "%s is already there.", slash ? slash + 1 : moves[i].to);
            *nmoves = 0;
            return false;
        }
    return true;
}

bool tb_recs_copy_target(const tb_rec *rec, const char *fmt, char *out, size_t n)
{
    char folder[TB_PATH], base[TB_PATH];
    if (!fmt || !fmt[0] || strchr(fmt, '/')) return false;
    folder_of(rec->path, folder, sizeof folder);
    const char *sep = tb_streq(folder, "/") ? "" : "/";
    for (int k = 1; k < 100000; k++) {
        int l = k == 1 ? snprintf(base, sizeof base, "%s%s%s.%s", folder, sep, rec->name, fmt)
                       : snprintf(base, sizeof base, "%s%s%s (%d).%s", folder, sep, rec->name, k, fmt);
        if (l < 0 || (size_t)l >= sizeof base || (size_t)l >= n) return false;
        if (!lexists(base)) return tb_copy(out, n, base);
    }
    return false;
}

/* ---- the transcriber ---------------------------------------------------------------------------- */

/* a transcriber killed for memory leaves "working" behind, and its pid may be someone else's by now: it
 * counts as alive only if the process of that pid is called tapebox-scribe */
static bool is_scribe_process(long pid)
{
    char path[48], comm[32];
    snprintf(path, sizeof path, "/proc/%ld/comm", pid);
    FILE *f = fopen(path, "re");
    if (!f) return false;
    bool ok = fgets(comm, sizeof comm, f) != NULL;
    fclose(f);
    if (!ok) return false;
    comm[strcspn(comm, "\n")] = '\0';
    return strcmp(comm, "tapebox-scribe") == 0;
}

bool tb_scribe_alive(long pid)
{
    return pid >= 1 && is_scribe_process(pid);
}

static bool scribe_parse(const char *run_dir, tb_scribe_info *out)
{
    char path[TB_PATH + 16], text[4096], key[32];
    double pid = 0, pct = 0, done = 0, recorded = 0;
    memset(out, 0, sizeof *out);
    if (snprintf(path, sizeof path, "%s/scribe.json", run_dir) >= (int)sizeof path) return false;
    FILE *f = fopen(path, "re");
    if (!f) return false;
    size_t len = fread(text, 1, sizeof text, f);
    fclose(f);
    if (len == sizeof text) return false; /* the file is some hundred bytes: this is not it */
    tb_jr j;
    tb_jr_open(&j, text, len);
    if (!tb_jr_enter(&j, '{')) return false;
    while (tb_jr_key(&j, key, sizeof key)) {
        bool ok;
        if (tb_streq(key, "pid")) ok = tb_jr_number(&j, &pid);
        else if (tb_streq(key, "percent")) ok = tb_jr_number(&j, &pct);
        else if (tb_streq(key, "seconds_done")) ok = tb_jr_number(&j, &done);
        else if (tb_streq(key, "seconds_recorded")) ok = tb_jr_number(&j, &recorded);
        else if (tb_streq(key, "recording")) ok = tb_jr_copy(&j, out->recording, sizeof out->recording);
        else if (tb_streq(key, "state")) ok = tb_jr_copy(&j, out->state, sizeof out->state);
        else if (tb_streq(key, "msg")) ok = tb_jr_copy(&j, out->msg, sizeof out->msg);
        else ok = tb_jr_skip(&j);
        if (!ok) return false;
    }
    if (j.bad) return false;
    out->percent = pct < 0 ? 0 : pct > 100 ? 100 : (int)pct;
    out->pid = pid >= 1 && pid <= 2147483647.0 ? (long)pid : 0;
    bool live = tb_streq(out->state, "live");
    if (live) { /* finite and not negative: a lag is made of these */
        out->seconds_done = done >= 0 && done < 1e9 ? done : 0;
        out->seconds_recorded = recorded >= 0 && recorded < 1e9 ? recorded : 0;
    }
    if (live || tb_streq(out->state, "working")) { /* a transcriber that is gone leaves these behind */
        if (out->pid == 0 || !is_scribe_process(out->pid)) return false;
    }
    return true;
}

bool tb_scribe_read(const char *run_dir, tb_scribe_info *out)
{
    if (scribe_parse(run_dir, out)) return true;
    memset(out, 0, sizeof *out); /* nothing half read is left behind */
    return false;
}

bool tb_scribe_status_pid(const char *run_dir, char *recording, size_t rn, char *state, size_t sn, int *percent, char *msg, size_t mn, long *pid_out)
{
    tb_scribe_info i;
    if (!tb_scribe_read(run_dir, &i)) return false;
    if (rn) tb_copy(recording, rn, i.recording);
    if (sn) tb_copy(state, sn, i.state);
    if (mn) tb_copy(msg, mn, i.msg);
    *percent = i.percent;
    if (pid_out) *pid_out = i.pid;
    return true;
}

bool tb_scribe_status(const char *run_dir, char *recording, size_t rn, char *state, size_t sn, int *percent, char *msg, size_t mn)
{
    return tb_scribe_status_pid(run_dir, recording, rn, state, sn, percent, msg, mn, NULL);
}
