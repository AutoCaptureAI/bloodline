#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t cpu_last_total;
static uint64_t cpu_last_idle;
static uint64_t cpu_last_ns;
static uint64_t cpu_cached_pct;
static char audio_path[4096];
static uint32_t audio_rate;
static pid_t audio_pid;
static uint64_t audio_start_ns;
static double audio_seek_s;

static uint64_t monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int copy_path(const unsigned char *bytes, size_t n, char *out, size_t cap) {
    if (bytes == NULL || n == 0 || n >= cap) {
        return -1;
    }
    memcpy(out, bytes, n);
    out[n] = '\0';
    return 0;
}

int bl_linux_chdir_bytes(const unsigned char *bytes, size_t n) {
    char path[4096];
    if (copy_path(bytes, n, path, sizeof(path)) != 0) {
        return -1;
    }
    return chdir(path);
}

void bl_linux_audio_set_path_bytes(const unsigned char *bytes, size_t n) {
    audio_path[0] = '\0';
    if (copy_path(bytes, n, audio_path, sizeof(audio_path)) != 0) {
        return;
    }
}

uint64_t bl_linux_disk_mib(void) {
    struct statvfs st;
    if (statvfs(".", &st) != 0) {
        return 0;
    }
    uint64_t avail = (uint64_t)st.f_bavail * (uint64_t)st.f_frsize;
    return avail / (1024u * 1024u);
}

static int read_line(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    ssize_t n = read(fd, buf, cap - 1u);
    int err = errno;
    close(fd);
    if (n < 0) {
        errno = err;
        return -1;
    }
    buf[(size_t)n] = '\0';
    return 0;
}

uint64_t bl_linux_cpu_percent(void) {
    char buf[512];
    if (read_line("/proc/stat", buf, sizeof(buf)) != 0) {
        return 101;
    }
    unsigned long long user = 0, nice = 0, system = 0, idle = 0, iowait = 0;
    if (sscanf(buf, "cpu %llu %llu %llu %llu %llu", &user, &nice, &system, &idle, &iowait) < 4) {
        return 101;
    }
    uint64_t total = (uint64_t)(user + nice + system + idle + iowait);
    uint64_t idle_all = (uint64_t)(idle + iowait);
    uint64_t now = monotonic_ns();
    uint64_t pct = 101;
    if (cpu_last_ns != 0) {
        uint64_t dt = total - cpu_last_total;
        uint64_t di = idle_all - cpu_last_idle;
        if (dt > 0) {
            pct = 100ull * (dt - di) / dt;
            cpu_cached_pct = pct;
        } else {
            pct = cpu_cached_pct;
        }
    }
    cpu_last_total = total;
    cpu_last_idle = idle_all;
    cpu_last_ns = now;
    return pct <= 100 ? pct : 101;
}

void bl_linux_audio_stop(void) {
    pid_t pid = audio_pid;
    audio_pid = 0;
    audio_start_ns = 0;
    audio_seek_s = 0.0;
    if (pid <= 0) {
        return;
    }
    kill(-pid, SIGTERM);
    for (int i = 0; i < 40; i++) {
        int status = 0;
        pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid || (got < 0 && errno == ECHILD)) {
            return;
        }
        struct timespec ts = {0, 20000000};
        nanosleep(&ts, NULL);
    }
    kill(-pid, SIGKILL);
    (void)waitpid(pid, NULL, 0);
}

void bl_linux_audio_set_rate(uint32_t rate) { audio_rate = rate; }

void bl_linux_audio_set_path(const char *path) {
    audio_path[0] = '\0';
    if (path == NULL || path[0] == '\0') {
        return;
    }
    strncpy(audio_path, path, sizeof(audio_path) - 1u);
    audio_path[sizeof(audio_path) - 1u] = '\0';
}

int bl_linux_audio_play(const char *path, uint32_t sample, uint32_t rate) {
    bl_linux_audio_stop();
    if (path == NULL || path[0] == '\0') {
        path = audio_path;
    }
    if (path == NULL || path[0] == '\0' || rate == 0 || rate > 384000) {
        return 0;
    }
    double start = (double)sample / (double)rate;
    audio_seek_s = start;
    char seek[64];
    snprintf(seek, sizeof(seek), "%.6f", start);
    pid_t pid = fork();
    if (pid < 0) {
        return 0;
    }
    if (pid == 0) {
        setsid();
        const char *player = NULL;
        if (access("/usr/bin/ffplay", X_OK) == 0) {
            player = "/usr/bin/ffplay";
        } else if (access("/usr/bin/pw-play", X_OK) == 0) {
            player = "/usr/bin/pw-play";
        } else {
            _exit(127);
        }
        if (player[7] == 'f') {
            execl(player, "ffplay", "-nodisp", "-autoexit", "-loglevel", "quiet", "-ss", seek,
                  path, (char *)NULL);
        } else {
            execl(player, "pw-play", path, (char *)NULL);
        }
        _exit(127);
    }
    audio_pid = pid;
    audio_start_ns = monotonic_ns();
    return (int)rate;
}

int bl_linux_audio_begin(uint32_t sample, uint32_t rate) {
    if (rate == 0) {
        rate = audio_rate;
    }
    return bl_linux_audio_play(NULL, sample, rate);
}

int64_t bl_linux_audio_position_us(void) {
    if (audio_pid <= 0) {
        return -1;
    }
    int status = 0;
    pid_t got = waitpid(audio_pid, &status, WNOHANG);
    if (got == audio_pid) {
        audio_pid = 0;
        return -1;
    }
    if (got < 0 && errno != EINTR) {
        audio_pid = 0;
        return -1;
    }
    uint64_t elapsed = monotonic_ns() - audio_start_ns;
    return (int64_t)(audio_seek_s * 1000000.0) + (int64_t)(elapsed / 1000ull);
}

static int exe_in_path(const char *name, char *out, size_t cap) {
    const char *path = getenv("PATH");
    if (path == NULL || path[0] == '\0') path = "/usr/local/bin:/usr/bin:/bin";
    const char *p = path;
    while (*p != '\0') {
        const char *end = strchr(p, ':');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n > 0 && n + strlen(name) + 2 < cap) {
            memcpy(out, p, n);
            out[n] = '/';
            strcpy(out + n + 1, name);
            if (access(out, X_OK) == 0) return 1;
        }
        if (end == NULL) break;
        p = end + 1;
    }
    return 0;
}

static int have_display(void) {
    const char *w = getenv("WAYLAND_DISPLAY");
    const char *x = getenv("DISPLAY");
    return (w != NULL && w[0] != '\0') || (x != NULL && x[0] != '\0');
}

/* ---- Linux desktop error popup ---- */

/* 0 stderr only, 1 zenity dialog, 2 desktop notification. */
uint32_t bl_linux_alert_backend(void) {
    if (!have_display()) return 0;
    char exe[4096];
    if (exe_in_path("zenity", exe, sizeof(exe))) return 1;
    if (exe_in_path("notify-send", exe, sizeof(exe))) return 2;
    return 0;
}

static void spawn_detached(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t inner = fork();
        if (inner < 0) _exit(127);
        if (inner > 0) _exit(0);
        setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    (void)waitpid(pid, NULL, 0);
}

void bl_linux_alert_show(const unsigned char *text, size_t n) {
    char body[2048];
    if (text == NULL || n == 0) return;
    if (n >= sizeof(body)) n = sizeof(body) - 1;
    memcpy(body, text, n);
    body[n] = '\0';
    uint32_t backend = bl_linux_alert_backend();
    char exe[4096];
    if (backend == 1 && exe_in_path("zenity", exe, sizeof(exe))) {
        char arg[2060];
        snprintf(arg, sizeof(arg), "--text=%s", body);
        char *argv[] = {exe, "--error", "--title=Bloodline", "--no-markup", arg, NULL};
        spawn_detached(argv);
    } else if (backend == 2 && exe_in_path("notify-send", exe, sizeof(exe))) {
        char *argv[] = {exe, "--app-name=Bloodline", "--urgency=critical", "Bloodline", body, NULL};
        spawn_detached(argv);
    }
}
