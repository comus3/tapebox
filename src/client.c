#include "client.h"

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "conn.h"
#include "paths.h"
#include "util.h"

#define LINE_MAX_ 40000

/* one line (without its line break); false at the end of the stream */
static bool read_line(int fd, char *line, size_t cap)
{
    size_t len = 0;
    for (;;) {
        char c;
        ssize_t n = recv(fd, &c, 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        if (c == '\n') break;
        if (len + 1 < cap) line[len++] = c;
    }
    line[len] = '\0';
    return true;
}

static void notify(const char *title, const char *body)
{
    fflush(NULL);
    execlp("notify-send", "notify-send", "-a", "Tapebox", "-t", "4000", title, body, (char *)NULL);
}

/* the live transcript is behind the recording by so much: a line under the status, while a transcriber that is really
 * there writes down the recording the engine is making (the file outlives a transcriber that was killed, and a
 * follower still at its backlog after the stop is no longer live). A follower that writes nothing live (no model
 * light enough) says why instead. The same reading as tb_scribe_read (recs.c), which is the terminal UI's and brings
 * the transcript reader with it: the recorder keeps its few top-level fields. answer: the engine's status. */
static void live_line(const char *run_dir, const char *answer)
{
    char engine_state[16] = "", file[TB_PATH] = "", recording[TB_PATH] = "", msg[200] = "";
    tb_json_str(answer, "state", engine_state, sizeof engine_state);
    if (strcmp(engine_state, "recording") != 0 && strcmp(engine_state, "paused") != 0) return;
    if (!tb_json_str(answer, "file", file, sizeof file) || !file[0]) return;
    char path[TB_PATH + 16], text[4096 + 1], state[16] = "", comm_path[48], comm[32] = "";
    double pid = 0, done = 0, recorded = 0;
    if (snprintf(path, sizeof path, "%s/scribe.json", run_dir) >= (int)sizeof path) return;
    FILE *f = fopen(path, "re");
    if (!f) return;
    size_t len = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (len == sizeof text - 1) return; /* the file is some hundred bytes: this is not it (4095 at most, as recs.c) */
    text[len] = '\0';
    if (!tb_json_str(text, "state", state, sizeof state) || strcmp(state, "live") != 0) return;
    if (!tb_json_str(text, "recording", recording, sizeof recording) || strcmp(recording, file) != 0) return;
    tb_json_str(text, "msg", msg, sizeof msg);
    if (!tb_json_num(text, "pid", &pid) || pid < 1 || pid > 2147483647.0) return;
    tb_json_num(text, "seconds_done", &done);
    tb_json_num(text, "seconds_recorded", &recorded);
    if (!(done >= 0 && done < 1e9)) done = 0; /* finite and not negative, as tb_scribe_read keeps them */
    if (!(recorded >= 0 && recorded < 1e9)) recorded = 0;
    snprintf(comm_path, sizeof comm_path, "/proc/%ld/comm", (long)pid);
    f = fopen(comm_path, "re");
    if (!f) return;
    bool ok = fgets(comm, sizeof comm, f) != NULL;
    fclose(f);
    comm[strcspn(comm, "\n")] = '\0';
    if (!ok || strcmp(comm, "tapebox-scribe") != 0) return;
    if (msg[0]) {
        printf("live transcript: %s\n", msg);
        return;
    }
    long behind = lround(recorded - done);
    printf("writing down live: %ld s behind\n", behind < 0 ? 0 : behind);
}

int tb_client_usage(FILE *to)
{
    fputs("usage: tapebox                                                    the window: tapebox-ui in a terminal, else tapebox-gui\n"
          "       tapebox start [NAME] | stop | toggle | pause | resume     record (toggle: start or stop)\n"
          "       tapebox status [--json]                                    what runs, the mixer, who is plugged in\n"
          "       tapebox set NAME VALUE                                     mic.volume -3, call.mute on, format mp3...\n"
          "       tapebox pin APP | unpin APP                                an app that always counts as the call\n"
          "       tapebox watch [quiet]                                      the engine's events, one JSON line each (quiet: no levels)\n"
          "       tapebox info FILE... | peaks FILE [BINS] | convert FROM TO finished files\n"
          "       tapebox share FILE [options]                               a web page, video, subtitles to send (share --help)\n"
          "       tapebox transcribe FILE [options]                          what is said in a recording, and by whom\n"
          "       tapebox ui                                                 the recorder's window in this terminal (mixer, recordings, playback)\n"
          "       tapebox gui [--theme glass|ice|FILE.css]                   the graphical window (when tapebox-gui is installed)\n"
          "       tapebox bar                                                a status bar module (waybar): one JSON line per change\n"
          "       tapebox quit [force] | engine | --version | --help\n"
          "options: --notify (a desktop notification with the answer), --json (the raw answer)\n",
          to);
    return to == stdout ? 0 : 2;
}

static int usage(void)
{
    return tb_client_usage(stderr);
}

int tb_client_main(int argc, char **argv)
{
    bool json = false, want_notify = false;
    char request[2048] = "";
    tb_buf rb;
    tb_buf_init(&rb, request, sizeof request);
    const char *cmd = NULL;
    /* --help anywhere is a question, never a word of the request (`start --help` once named a recording) */
    for (int i = 0; i < argc; i++)
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) return tb_client_usage(stdout);
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0) {
            json = true;
        } else if (strcmp(argv[i], "--notify") == 0) {
            want_notify = true;
        } else {
            if (strpbrk(argv[i], "\r\n")) return usage();
            if (!cmd) cmd = argv[i];
            tb_buf_addf(&rb, "%s%s", rb.len ? " " : "", argv[i]);
        }
    }
    static const char *const known[] = {"start", "stop", "toggle", "pause", "resume", "status", "set", "pin", "unpin", "watch", "quit", "ping"};
    bool ok_cmd = false;
    for (size_t i = 0; cmd && i < TB_LEN(known); i++)
        if (strcmp(cmd, known[i]) == 0) ok_cmd = true;
    if (!ok_cmd || rb.overflow) return usage();
    bool is_status = strcmp(cmd, "status") == 0;
    if (is_status && !json) tb_buf_add(&rb, " text");
    tb_buf_add(&rb, "\n");
    if (rb.overflow) return usage();

    char run_dir[TB_PATH];
    if (!tb_run_dir(run_dir, sizeof run_dir, true)) {
        fputs("tapebox: cannot make the run directory\n", stderr);
        return 1;
    }
    static char line[LINE_MAX_], msg[LINE_MAX_];
    bool ok = false, got = false;
    /* An engine with nothing to do leaves after a few seconds. A request that reaches it in that very moment
     * gets no answer: the engine did nothing with it, so it is asked again (of a new engine, if need be). */
    for (int attempt = 0; !got; attempt++) {
        int fd = tb_conn_connect(run_dir);
        if (fd < 0) {
            /* nothing runs: these have their answer already, without waking the sound system */
            static const char *const idle_only[] = {"stop", "pause", "resume", "quit"};
            for (size_t i = 0; i < TB_LEN(idle_only); i++) {
                if (strcmp(cmd, idle_only[i]) != 0) continue;
                if (json)
                    printf("{\"re\":\"%s\",\"ok\":%s,\"msg\":\"not recording\",\"state\":\"idle\"}\n", cmd,
                           strcmp(cmd, "quit") == 0 ? "true" : "false");
                else
                    puts("not recording");
                return strcmp(cmd, "quit") == 0 ? 0 : 1;
            }
            if (!tb_conn_spawn_engine(run_dir)) {
                fputs("tapebox: cannot start the engine\n", stderr);
                return 3;
            }
            for (int i = 0; i < 100 && fd < 0; i++) {
                const struct timespec nap = {0, 50 * 1000 * 1000};
                nanosleep(&nap, NULL);
                fd = tb_conn_connect(run_dir);
            }
            if (fd < 0) {
                fprintf(stderr, "tapebox: the engine did not start (see %s/engine.log; is PipeWire running?)\n", run_dir);
                return 3;
            }
        }
        if (tb_conn_send(fd, request)) {
            if (strcmp(cmd, "watch") == 0) {
                while (read_line(fd, line, sizeof line)) {
                    puts(line);
                    fflush(stdout);
                }
                close(fd);
                return 0;
            }
            /* events may come before the answer (a watcher's): the answer is the line that names the request */
            char re[32];
            while (!got && read_line(fd, line, sizeof line)) got = tb_json_str(line, "re", re, sizeof re);
        }
        close(fd);
        if (!got && attempt >= 2) {
            fputs("tapebox: the engine went away\n", stderr);
            return 3;
        }
        if (!got) {
            const struct timespec nap = {0, 100 * 1000 * 1000};
            nanosleep(&nap, NULL);
        }
    }
    tb_json_bool(line, "ok", &ok);
    tb_json_str(line, "msg", msg, sizeof msg);
    if (json) {
        puts(line);
    } else if (msg[0]) {
        size_t len = strlen(msg);
        fputs(msg, ok ? stdout : stderr);
        if (msg[len - 1] != '\n') fputc('\n', ok ? stdout : stderr);
    }
    if (want_notify && !is_status) {
        char state[16] = "";
        tb_json_str(line, "state", state, sizeof state);
        const char *title = !ok ? "Tapebox" : strcmp(state, "recording") == 0 ? "Recording" : strcmp(state, "paused") == 0 ? "Recording paused" : "Recording saved";
        notify(title, msg);
    }
    if (is_status && !json) live_line(run_dir, line);
    return ok ? 0 : 1;
}
