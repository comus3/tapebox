#include "conn.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "util.h"

int tb_conn_connect(const char *run_dir)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (snprintf(addr.sun_path, sizeof addr.sun_path, "%s/engine.sock", run_dir) >= (int)sizeof addr.sun_path) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool tb_conn_send(int fd, const char *text)
{
    size_t len = strlen(text), at = 0;
    while (at < len) {
        ssize_t n = send(fd, text + at, len - at, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += (size_t)n;
    }
    return true;
}

/* The tapebox program: this one when it is called tapebox, else TAPEBOX_BIN, else `tapebox` next to this
 * executable (tapebox-ui lives beside it), else whatever PATH finds. */
void tb_conn_program(char *out, size_t n)
{
    char self[TB_PATH], sib[TB_PATH + 16];
    ssize_t len = readlink("/proc/self/exe", self, sizeof self - 1);
    const char *env = getenv("TAPEBOX_BIN");
    if (len > 0) {
        self[len] = '\0';
        char *slash = strrchr(self, '/');
        if (slash && strcmp(slash + 1, "tapebox") == 0) {
            tb_copy(out, n, self);
            return;
        }
        if (env && env[0]) {
            tb_copy(out, n, env);
            return;
        }
        if (slash) {
            *slash = '\0';
            snprintf(sib, sizeof sib, "%s/tapebox", self);
            if (access(sib, X_OK) == 0) {
                tb_copy(out, n, sib);
                return;
            }
        }
    }
    tb_copy(out, n, env && env[0] ? env : "tapebox");
}

/* the engine as a process of its own: it must outlive this command, and whoever started it */
bool tb_conn_spawn_engine(const char *run_dir)
{
    char self[TB_PATH], log[TB_PATH + 16];
    tb_conn_program(self, sizeof self);
    snprintf(log, sizeof log, "%s/engine.log", run_dir);
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        if (setsid() < 0) _exit(1);
        sigset_t none; /* a caller that blocks SIGCHLD (the UI reads it from a signalfd) must not pass that on */
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        signal(SIGPIPE, SIG_DFL); /* nor an ignored SIGPIPE */
        pid_t inner = fork();
        if (inner != 0) _exit(inner < 0 ? 1 : 0);
        int null = open("/dev/null", O_RDONLY);
        /* the log keeps what earlier engines said (why one died), within reason */
        struct stat st;
        int out = open(log, O_WRONLY | O_CREAT | O_APPEND | (stat(log, &st) == 0 && st.st_size > 262144 ? O_TRUNC : 0), 0600);
        if (null >= 0) dup2(null, 0);
        if (out >= 0) {
            dup2(out, 1);
            dup2(out, 2);
        }
        for (int fd = 3; fd < 64; fd++) close(fd);
        execlp(self, "tapebox", "engine", (char *)NULL); /* execlp: a bare name is looked up on PATH */
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
