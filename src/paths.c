#include "paths.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

const char *tb_home(void)
{
    const char *home = getenv("HOME");
    if (home && home[0] == '/') return home;
    const struct passwd *pw = getpwuid(getuid());
    return pw && pw->pw_dir ? pw->pw_dir : "/";
}

bool tb_mkdirs(const char *path, unsigned mode)
{
    char tmp[TB_PATH];
    if (!tb_copy(tmp, sizeof tmp, path) || !tmp[0]) return false;
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST) return false;
        *p = '/';
    }
    if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST) return false;
    struct stat st;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

bool tb_dir_is_private(const char *path)
{
    struct stat st;
    /* lstat: a link somebody put there is not a directory of ours, wherever it leads */
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) return false;
    return (st.st_mode & 077) == 0 || chmod(path, 0700) == 0;
}

bool tb_run_dir(char *out, size_t n, bool make)
{
    const char *own = getenv("TAPEBOX_RUN_DIR"), *run = getenv("XDG_RUNTIME_DIR");
    bool shared = false; /* in /tmp, where everybody can make a directory of that name first */
    int len;
    if (own && own[0] == '/')
        len = snprintf(out, n, "%s", own);
    else if (run && run[0] == '/')
        len = snprintf(out, n, "%s/tapebox", run);
    else {
        shared = true;
        len = snprintf(out, n, "/tmp/tapebox-%ld", (long)getuid());
    }
    if (len < 0 || (size_t)len >= n) return false;
    if (make && !tb_mkdirs(out, 0700)) return false;
    return !shared || tb_dir_is_private(out) || (!make && access(out, F_OK) != 0);
}

bool tb_settings_path(char *out, size_t n, bool make_dir)
{
    const char *own = getenv("TAPEBOX_SETTINGS"), *cfg = getenv("XDG_CONFIG_HOME");
    int len;
    if (own && own[0] == '/')
        len = snprintf(out, n, "%s", own);
    else if (cfg && cfg[0] == '/')
        len = snprintf(out, n, "%s/tapebox/settings.conf", cfg);
    else
        len = snprintf(out, n, "%s/.config/tapebox/settings.conf", tb_home());
    if (len < 0 || (size_t)len >= n) return false;
    if (!make_dir) return true;
    char dir[TB_PATH];
    tb_copy(dir, sizeof dir, out);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return true;
    *slash = '\0';
    return tb_mkdirs(dir, 0755);
}

bool tb_live_dir(char *out, size_t n, bool make)
{
    const char *cache = getenv("XDG_CACHE_HOME");
    int len;
    if (cache && cache[0] == '/')
        len = snprintf(out, n, "%s/tapebox/live", cache);
    else
        len = snprintf(out, n, "%s/.cache/tapebox/live", tb_home());
    if (len < 0 || (size_t)len >= n) return false;
    if (!make) return true;
    if (!tb_mkdirs(out, 0700)) return false;
    /* what is said in a call: nobody else reads it, even when the folder was there before */
    return chmod(out, 0700) == 0;
}

bool tb_live_files_for(const char *recording, tb_live_files *out)
{
    memset(out, 0, sizeof *out);
    if (!recording) return false;
    const char *slash = strrchr(recording, '/');
    char base[TB_PATH];
    if (!tb_copy(base, sizeof base, slash ? slash + 1 : recording)) return false;
    char *dot = strrchr(base, '.');
    if (dot && dot != base) *dot = '\0';
    char dir[TB_PATH];
    if (!base[0] || !tb_live_dir(dir, sizeof dir, false)) return false;
    struct {
        char *to;
        const char *suffix;
    } each[] = {{out->mic, ".mic.raw"}, {out->them, ".them.raw"}, {out->done, ".done"},
                {out->stopped, ".stopped"}, {out->json, ".transcript.live.json"}};
    for (size_t i = 0; i < TB_LEN(each); i++) {
        int len = snprintf(each[i].to, TB_PATH, "%s/%s%s", dir, base, each[i].suffix);
        if (len < 0 || len >= TB_PATH) {
            memset(out, 0, sizeof *out);
            return false;
        }
    }
    return true;
}

void tb_live_remove(const tb_live_files *f)
{
    const char *each[] = {f->mic, f->them, f->done, f->stopped, f->json};
    for (size_t i = 0; i < TB_LEN(each); i++)
        if (each[i][0]) unlink(each[i]); /* not there: nothing to do */
    /* the engine's .done on its way (a crash between writing and renaming it), and the transcript so far on
     * its way (a follower killed in the middle of a write): text of the call, never left behind */
    const char *parted[] = {f->done, f->json};
    for (size_t i = 0; i < TB_LEN(parted); i++) {
        char part[TB_PATH + 8];
        if (parted[i][0] && snprintf(part, sizeof part, "%s.part", parted[i]) < (int)sizeof part) unlink(part);
    }
}

/* one of the names the live files have: the sweep removes nothing else, whatever was put in the folder */
static bool live_name(const char *name)
{
    static const char *const suffix[] = {".mic.raw", ".them.raw", ".done", ".done.part", ".stopped", ".transcript.live.json",
                                         ".transcript.live.json.part"};
    size_t len = strlen(name);
    for (size_t i = 0; i < TB_LEN(suffix); i++) {
        size_t sl = strlen(suffix[i]);
        if (len > sl && strcmp(name + len - sl, suffix[i]) == 0) return true;
    }
    return false;
}

int tb_live_sweep(double max_age_s)
{
    char dir[TB_PATH];
    if (!tb_live_dir(dir, sizeof dir, false)) return 0;
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (dfd < 0) return 0;
    DIR *d = fdopendir(dfd);
    if (!d) {
        close(dfd);
        return 0;
    }
    time_t now = time(NULL);
    int removed = 0;
    const struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        struct stat st;
        if (!live_name(de->d_name)) continue; /* "." and ".." too */
        if (fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(st.st_mode)) continue;
        if (difftime(now, st.st_mtime) <= max_age_s) continue;
        if (unlinkat(dfd, de->d_name, 0) == 0) removed++;
    }
    closedir(d);
    return removed;
}
