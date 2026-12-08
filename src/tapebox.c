/* tapebox: an audio recorder for calls. Three inputs on PipeWire (the microphone, the call, the other
 * sounds) with a mixer, recorded to one file (and one per input when asked). See README.md. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bar.h"
#include "client.h"
#include "engine.h"
#include "files.h"
#include "share.h"
#include "util.h"

#define MAX_BINS 8192

static int cmd_info(int argc, char **argv)
{
    int bad = 0;
    for (int i = 0; i < argc; i++) {
        tb_file_info info;
        char err[TB_PATH + 128], out[TB_PATH * 2 + 256];
        tb_buf b;
        tb_buf_init(&b, out, sizeof out);
        tb_buf_add(&b, "{\"file\":");
        tb_buf_json(&b, argv[i]);
        if (tb_file_info_read(argv[i], &info, err, sizeof err)) {
            tb_buf_addf(&b, ",\"ok\":true,\"seconds\":%.3f,\"rate\":%d,\"channels\":%d}", info.seconds, info.rate, info.channels);
        } else {
            tb_buf_add(&b, ",\"ok\":false,\"msg\":");
            tb_buf_json(&b, err);
            tb_buf_add(&b, "}");
            bad = 1;
        }
        puts(out);
    }
    return bad;
}

static int cmd_peaks(int argc, char **argv)
{
    static float peaks[MAX_BINS];
    int bins = argc > 1 ? atoi(argv[1]) : 400;
    tb_file_info info;
    char err[TB_PATH + 128];
    if (bins < 1 || bins > MAX_BINS) {
        fprintf(stderr, "tapebox: the number of slices is 1 to %d\n", MAX_BINS);
        return 2;
    }
    if (!tb_file_peaks(argv[0], bins, peaks, &info, err, sizeof err)) {
        fprintf(stderr, "tapebox: %s\n", err);
        return 1;
    }
    printf("{\"seconds\":%.3f,\"rate\":%d,\"channels\":%d,\"peaks\":[", info.seconds, info.rate, info.channels);
    for (int i = 0; i < bins; i++) printf(i ? ",%.3f" : "%.3f", (double)peaks[i]);
    puts("]}");
    return 0;
}

/* a program that lives next to this one (tapebox-scribe, tapebox-ui): its path there, else the bare name, which
 * PATH then finds */
static void sibling(const char *name, char *out, size_t n)
{
    char self[TB_PATH];
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    char *slash = NULL;
    if (len > 0) {
        self[len] = '\0';
        slash = strrchr(self, '/');
    }
    if (slash) {
        *slash = '\0';
        snprintf(out, n, "%s/%s", self, name);
    }
    if (!slash || access(out, X_OK) != 0) snprintf(out, n, "%s", name);
}

/* a program next to this one, else on PATH: true when there is one, its path in out (else the bare name) */
static bool installed(const char *name, char *out, size_t n)
{
    sibling(name, out, n);
    if (strchr(out, '/')) return true;
    const char *path = getenv("PATH");
    for (const char *p = path; p && *p;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        /* an empty entry would be the current directory: not a place this looks in */
        if (len > 0 && len < n && snprintf(out, n, "%.*s/%s", (int)len, p, name) < (int)n && access(out, X_OK) == 0)
            return true;
        if (!end) break;
        p = end + 1;
    }
    snprintf(out, n, "%s", name);
    return false;
}

/* a program of the package started in place of this one with argv as its arguments; `missing`: what to say when it
 * is not installed */
static int exec_program(const char *name, int argc, char **argv, const char *missing)
{
    char prog[TB_PATH + 32];
    installed(name, prog, sizeof prog);
    char **args = calloc((size_t)argc + 2, sizeof *args);
    if (!args) return 1;
    args[0] = prog;
    for (int i = 0; i < argc; i++) args[i + 1] = argv[i];
    fflush(NULL);
    execvp(prog, args);
    if (errno == ENOENT)
        fprintf(stderr, "tapebox: %s\n", missing);
    else
        fprintf(stderr, "tapebox: %s: %s\n", prog, strerror(errno));
    free(args);
    return 1;
}

/* `tapebox ui`: the terminal window over the engine is a program of its own (tapebox-ui), started in place */
static int cmd_ui(int argc, char **argv)
{
    return exec_program("tapebox-ui", argc, argv, "this tapebox has no terminal UI (tapebox-ui is not installed next to it)");
}

/* `tapebox gui`: the graphical window (tapebox-gui: GTK 4 through PyGObject, an optional part of the package) */
static int cmd_gui(int argc, char **argv)
{
    return exec_program("tapebox-gui", argc, argv, "this tapebox has no graphical window (tapebox-gui is not installed)");
}

/* `tapebox` alone: the window that fits where it was asked from. A terminal (stdin and stdout) gets the terminal UI;
 * a desktop launcher, a key bind (no terminal, a display) gets the graphical window when it is installed; anything
 * else, the list of commands. */
static int cmd_window(char **argv)
{
    char gui[TB_PATH + 32];
    const char *wayland = getenv("WAYLAND_DISPLAY"), *x11 = getenv("DISPLAY");
    if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) return cmd_ui(0, argv);
    if (((wayland && wayland[0]) || (x11 && x11[0])) && installed("tapebox-gui", gui, sizeof gui)) return cmd_gui(0, argv);
    return tb_client_usage(stderr);
}

/* --help (or -h) anywhere: asks, never acts */
static bool wants_help(int argc, char **argv)
{
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) return true;
    return false;
}

/* `tapebox transcribe ...`: the transcriber is a program of its own (tapebox-scribe, next to this one:
 * the speech models' libraries are big, and the recorder has no use for them). It is started in a
 * memory-limited scope of the user's systemd when there is one (TAPEBOX_SCRIBE_MEMORY, 8G by default,
 * 0 for no limit): a transcription gone wrong must never take the machine with it. */
static int cmd_transcribe(int argc, char **argv)
{
    char scribe[TB_PATH + 32], limit[64], socket[TB_PATH];
    const char *memory = getenv("TAPEBOX_SCRIBE_MEMORY"), *run = getenv("XDG_RUNTIME_DIR");
    /* TAPEBOX_SCRIBE: another transcriber (an absolute path to a program), the one the engine checked for */
    const char *own = getenv("TAPEBOX_SCRIBE");
    struct stat st;
    if (!(own && own[0] == '/' && stat(own, &st) == 0 && S_ISREG(st.st_mode) && access(own, X_OK) == 0 &&
          tb_copy(scribe, sizeof scribe, own)))
        sibling("tapebox-scribe", scribe, sizeof scribe);
    char **args = calloc((size_t)argc + 12, sizeof *args);
    if (!args) return 1;
    if (!memory || !memory[0]) memory = "8G";
    /* --name / --text only rewrite a small file, --help only prints: no scope for those */
    bool help = false;
    for (int i = 0; i < argc; i++) help = help || tb_streq(argv[i], "--help") || tb_streq(argv[i], "-h");
    bool heavy = !help && !(argc >= 1 && (tb_streq(argv[0], "--name") || tb_streq(argv[0], "--text") || tb_streq(argv[0], "--version") ||
                                 tb_streq(argv[0], "--known") || tb_streq(argv[0], "--forget")));
    if (heavy && !tb_streq(memory, "0") && run && run[0] == '/' &&
        snprintf(socket, sizeof socket, "%s/systemd/private", run) < (int)sizeof socket && access(socket, F_OK) == 0 &&
        snprintf(limit, sizeof limit, "MemoryMax=%s", memory) < (int)sizeof limit) {
        static char systemd_run[] = "systemd-run", user[] = "--user", scope[] = "--scope", quiet[] = "--quiet",
                    collect[] = "--collect", property[] = "-p", noswap[] = "MemorySwapMax=0", end[] = "--";
        int k = 0;
        args[k++] = systemd_run;
        args[k++] = user;
        args[k++] = scope;
        args[k++] = quiet;
        args[k++] = collect;
        args[k++] = property;
        args[k++] = limit;
        args[k++] = property;
        args[k++] = noswap;
        args[k++] = end;
        args[k++] = scribe;
        for (int i = 0; i < argc; i++) args[k++] = argv[i];
        fflush(NULL);
        execvp(args[0], args);
        /* no systemd-run after all: without the limit */
    }
    args[0] = scribe;
    for (int i = 0; i < argc; i++) args[i + 1] = argv[i];
    args[argc + 1] = NULL;
    fflush(NULL);
    execvp(scribe, args);
    if (errno == ENOENT)
        fprintf(stderr, "tapebox: this tapebox has no transcriber (tapebox-scribe is built when whisper.cpp is installed)\n");
    else
        fprintf(stderr, "tapebox: %s: %s\n", scribe, strerror(errno));
    free(args);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0)) {
        puts("tapebox " TAPEBOX_VERSION);
        return 0;
    }
    if (argc == 1) return cmd_window(argv + 1);
    if (argc >= 2 && strcmp(argv[1], "ui") == 0) return cmd_ui(argc - 2, argv + 2);
    if (argc == 2 && strcmp(argv[1], "engine") == 0) return tb_engine_main();
    if (argc >= 2 && strcmp(argv[1], "share") == 0) return tb_share_main(argc - 2, argv + 2);
    if (argc >= 2 && strcmp(argv[1], "gui") == 0) return cmd_gui(argc - 2, argv + 2);
    /* the windows and the transcriber say what they take themselves (each answers --help without acting) */
    if (argc >= 2 && strcmp(argv[1], "transcribe") == 0) return cmd_transcribe(argc - 2, argv + 2);
    if (wants_help(argc, argv) || strcmp(argv[1], "help") == 0) return tb_client_usage(stdout);
    if (argc == 2 && strcmp(argv[1], "bar") == 0) return tb_bar_main();
    if (argc >= 3 && strcmp(argv[1], "info") == 0) return cmd_info(argc - 2, argv + 2);
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "peaks") == 0) return cmd_peaks(argc - 2, argv + 2);
    if (argc == 4 && strcmp(argv[1], "convert") == 0) {
        char err[TB_PATH + 128];
        tb_file_convert_catch_signals();
        if (!tb_file_convert(argv[2], argv[3], err, sizeof err)) {
            fprintf(stderr, "tapebox: %s\n", err);
            return 1;
        }
        printf("%s\n", argv[3]);
        return 0;
    }
    return tb_client_main(argc - 1, argv + 1);
}
