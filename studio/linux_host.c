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

#include <dlfcn.h>
#include <pthread.h>

/* ---- Linux file and folder dialogs (xdg-desktop-portal FileChooser, zenity/kdialog fallback) ---- */

typedef unsigned int dbus_bool_t;
typedef unsigned int dbus_uint32_t;
typedef struct DBusError { const char *name; const char *message; unsigned int flags; void *padding; } DBusError;
typedef struct DBusMessageIter { void *dummy1; void *dummy2; dbus_uint32_t dummy3; int dummy4; int dummy5;
    int dummy6; int dummy7; int dummy8; int dummy9; int dummy10; int dummy11; int pad1; void *pad2; void *pad3; } DBusMessageIter;

typedef void (*fn_dbus_error_init)(DBusError *);
typedef dbus_bool_t (*fn_dbus_error_is_set)(const DBusError *);
typedef void (*fn_dbus_error_free)(DBusError *);
typedef void *(*fn_dbus_bus_get_private)(int, DBusError *);
typedef const char *(*fn_dbus_bus_get_unique_name)(void *);
typedef void (*fn_dbus_bus_add_match)(void *, const char *, DBusError *);
typedef void (*fn_dbus_connection_set_exit_on_disconnect)(void *, dbus_bool_t);
typedef void *(*fn_dbus_message_new_method_call)(const char *, const char *, const char *, const char *);
typedef void (*fn_dbus_message_unref)(void *);
typedef int (*fn_dbus_message_get_type)(void *);
typedef dbus_bool_t (*fn_dbus_message_is_signal)(void *, const char *, const char *);
typedef dbus_bool_t (*fn_dbus_message_has_path)(void *, const char *);
typedef void (*fn_dbus_message_iter_init_append)(void *, DBusMessageIter *);
typedef dbus_bool_t (*fn_dbus_message_iter_append_basic)(DBusMessageIter *, int, const void *);
typedef dbus_bool_t (*fn_dbus_message_iter_open_container)(DBusMessageIter *, int, const char *, DBusMessageIter *);
typedef dbus_bool_t (*fn_dbus_message_iter_close_container)(DBusMessageIter *, DBusMessageIter *);
typedef void *(*fn_dbus_connection_send_with_reply_and_block)(void *, void *, int, DBusError *);
typedef dbus_bool_t (*fn_dbus_connection_read_write)(void *, int);
typedef void *(*fn_dbus_connection_pop_message)(void *);
typedef void (*fn_dbus_connection_flush)(void *);
typedef void (*fn_dbus_connection_close)(void *);
typedef void (*fn_dbus_connection_unref)(void *);
typedef dbus_bool_t (*fn_dbus_message_iter_init)(void *, DBusMessageIter *);
typedef dbus_bool_t (*fn_dbus_message_iter_next)(DBusMessageIter *);
typedef int (*fn_dbus_message_iter_get_arg_type)(DBusMessageIter *);
typedef void (*fn_dbus_message_iter_recurse)(DBusMessageIter *, DBusMessageIter *);
typedef void (*fn_dbus_message_iter_get_basic)(DBusMessageIter *, void *);

typedef struct {
    int ready;
    fn_dbus_error_init error_init;
    fn_dbus_error_is_set error_is_set;
    fn_dbus_error_free error_free;
    fn_dbus_bus_get_private bus_get_private;
    fn_dbus_bus_get_unique_name bus_get_unique_name;
    fn_dbus_bus_add_match bus_add_match;
    fn_dbus_connection_set_exit_on_disconnect set_exit_on_disconnect;
    fn_dbus_message_new_method_call message_new_method_call;
    fn_dbus_message_unref message_unref;
    fn_dbus_message_get_type message_get_type;
    fn_dbus_message_is_signal message_is_signal;
    fn_dbus_message_has_path message_has_path;
    fn_dbus_message_iter_init_append iter_init_append;
    fn_dbus_message_iter_append_basic iter_append_basic;
    fn_dbus_message_iter_open_container iter_open_container;
    fn_dbus_message_iter_close_container iter_close_container;
    fn_dbus_connection_send_with_reply_and_block send_block;
    fn_dbus_connection_read_write read_write;
    fn_dbus_connection_pop_message pop_message;
    fn_dbus_connection_flush flush;
    fn_dbus_connection_close close;
    fn_dbus_connection_unref unref;
    fn_dbus_message_iter_init iter_init;
    fn_dbus_message_iter_next iter_next;
    fn_dbus_message_iter_get_arg_type iter_get_arg_type;
    fn_dbus_message_iter_recurse iter_recurse;
    fn_dbus_message_iter_get_basic iter_get_basic;
} bl_dbus_api;

static bl_dbus_api dbus_api;
static pthread_once_t dbus_once = PTHREAD_ONCE_INIT;

#define BL_DBUS_TYPE_BYTE ((int)'y')
#define BL_DBUS_TYPE_BOOLEAN ((int)'b')
#define BL_DBUS_TYPE_UINT32 ((int)'u')
#define BL_DBUS_TYPE_STRING ((int)'s')
#define BL_DBUS_TYPE_ARRAY ((int)'a')
#define BL_DBUS_TYPE_VARIANT ((int)'v')
#define BL_DBUS_TYPE_DICT_ENTRY ((int)'e')
#define BL_DBUS_TYPE_STRUCT ((int)'r')
#define BL_DBUS_TYPE_OBJECT_PATH ((int)'o')
#define BL_DBUS_TYPE_INVALID ((int)0)
#define BL_DBUS_BUS_SESSION 0
#define BL_DBUS_MESSAGE_TYPE_SIGNAL 4

static void load_dbus_api(void) {
    void *dl = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    if (dl == NULL) return;
#define BL_SYM(field, name) dbus_api.field = (void *)dlsym(dl, name); if (dbus_api.field == NULL) return;
    BL_SYM(error_init, "dbus_error_init")
    BL_SYM(error_is_set, "dbus_error_is_set")
    BL_SYM(error_free, "dbus_error_free")
    BL_SYM(bus_get_private, "dbus_bus_get_private")
    BL_SYM(bus_get_unique_name, "dbus_bus_get_unique_name")
    BL_SYM(bus_add_match, "dbus_bus_add_match")
    BL_SYM(set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect")
    BL_SYM(message_new_method_call, "dbus_message_new_method_call")
    BL_SYM(message_unref, "dbus_message_unref")
    BL_SYM(message_get_type, "dbus_message_get_type")
    BL_SYM(message_is_signal, "dbus_message_is_signal")
    BL_SYM(message_has_path, "dbus_message_has_path")
    BL_SYM(iter_init_append, "dbus_message_iter_init_append")
    BL_SYM(iter_append_basic, "dbus_message_iter_append_basic")
    BL_SYM(iter_open_container, "dbus_message_iter_open_container")
    BL_SYM(iter_close_container, "dbus_message_iter_close_container")
    BL_SYM(send_block, "dbus_connection_send_with_reply_and_block")
    BL_SYM(read_write, "dbus_connection_read_write")
    BL_SYM(pop_message, "dbus_connection_pop_message")
    BL_SYM(flush, "dbus_connection_flush")
    BL_SYM(close, "dbus_connection_close")
    BL_SYM(unref, "dbus_connection_unref")
    BL_SYM(iter_init, "dbus_message_iter_init")
    BL_SYM(iter_next, "dbus_message_iter_next")
    BL_SYM(iter_get_arg_type, "dbus_message_iter_get_arg_type")
    BL_SYM(iter_recurse, "dbus_message_iter_recurse")
    BL_SYM(iter_get_basic, "dbus_message_iter_get_basic")
#undef BL_SYM
    dbus_api.ready = 1;
}

static void dict_open(DBusMessageIter *arr, const char *key, const char *sig, DBusMessageIter *entry, DBusMessageIter *var) {
    dbus_api.iter_open_container(arr, BL_DBUS_TYPE_DICT_ENTRY, NULL, entry);
    dbus_api.iter_append_basic(entry, BL_DBUS_TYPE_STRING, &key);
    dbus_api.iter_open_container(entry, BL_DBUS_TYPE_VARIANT, sig, var);
}

static void dict_close(DBusMessageIter *arr, DBusMessageIter *entry, DBusMessageIter *var) {
    dbus_api.iter_close_container(entry, var);
    dbus_api.iter_close_container(arr, entry);
}

static void dict_string(DBusMessageIter *arr, const char *key, const char *value) {
    DBusMessageIter entry, var;
    dict_open(arr, key, "s", &entry, &var);
    dbus_api.iter_append_basic(&var, BL_DBUS_TYPE_STRING, &value);
    dict_close(arr, &entry, &var);
}

static void dict_bool(DBusMessageIter *arr, const char *key, int value) {
    DBusMessageIter entry, var;
    dbus_bool_t b = value ? 1 : 0;
    dict_open(arr, key, "b", &entry, &var);
    dbus_api.iter_append_basic(&var, BL_DBUS_TYPE_BOOLEAN, &b);
    dict_close(arr, &entry, &var);
}

static int ext_char_ok(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* exts: newline separated bare extensions. Adds lowercase and uppercase globs. */
static void dict_filters(DBusMessageIter *arr, const char *exts) {
    DBusMessageIter entry, var, filters, filter, globs, glob;
    dict_open(arr, "filters", "a(sa(us))", &entry, &var);
    dbus_api.iter_open_container(&var, BL_DBUS_TYPE_ARRAY, "(sa(us))", &filters);
    dbus_api.iter_open_container(&filters, BL_DBUS_TYPE_STRUCT, NULL, &filter);
    const char *label = "Supported files";
    dbus_api.iter_append_basic(&filter, BL_DBUS_TYPE_STRING, &label);
    dbus_api.iter_open_container(&filter, BL_DBUS_TYPE_ARRAY, "(us)", &globs);
    const char *p = exts;
    while (p != NULL && *p != '\0') {
        const char *end = strchr(p, '\n');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n > 0 && n < 16) {
            char lo[24], up[24];
            int ok = 1;
            for (size_t i = 0; i < n; i++) {
                if (!ext_char_ok(p[i])) { ok = 0; break; }
                char c = p[i];
                lo[i + 2] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
                up[i + 2] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
            }
            if (ok) {
                lo[0] = '*'; lo[1] = '.'; lo[n + 2] = '\0';
                up[0] = '*'; up[1] = '.'; up[n + 2] = '\0';
                dbus_uint32_t kind = 0;
                const char *plo = lo, *pup = up;
                dbus_api.iter_open_container(&globs, BL_DBUS_TYPE_STRUCT, NULL, &glob);
                dbus_api.iter_append_basic(&glob, BL_DBUS_TYPE_UINT32, &kind);
                dbus_api.iter_append_basic(&glob, BL_DBUS_TYPE_STRING, &plo);
                dbus_api.iter_close_container(&globs, &glob);
                if (strcmp(lo, up) != 0) {
                    dbus_api.iter_open_container(&globs, BL_DBUS_TYPE_STRUCT, NULL, &glob);
                    dbus_api.iter_append_basic(&glob, BL_DBUS_TYPE_UINT32, &kind);
                    dbus_api.iter_append_basic(&glob, BL_DBUS_TYPE_STRING, &pup);
                    dbus_api.iter_close_container(&globs, &glob);
                }
            }
        }
        if (end == NULL) break;
        p = end + 1;
    }
    dbus_api.iter_close_container(&filter, &globs);
    dbus_api.iter_close_container(&filters, &filter);
    dbus_api.iter_close_container(&var, &filters);
    dict_close(arr, &entry, &var);
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* file:// URI -> local path. Returns 0 on success. */
static int uri_to_path(const char *uri, char *out, size_t cap) {
    if (strncmp(uri, "file://", 7) != 0) return -1;
    const char *p = uri + 7;
    if (*p != '/' && *p != '\0') {
        /* file://localhost/path is fine; other hosts are not local. */
        if (strncmp(p, "localhost/", 10) == 0) p += 9;
        else return -1;
    }
    size_t o = 0;
    while (*p != '\0') {
        char c = *p;
        if (c == '%' && hex_value(p[1]) >= 0 && hex_value(p[2]) >= 0) {
            c = (char)(hex_value(p[1]) * 16 + hex_value(p[2]));
            p += 3;
        } else {
            p++;
        }
        if (o + 1 >= cap) return -1;
        out[o++] = c;
    }
    out[o] = '\0';
    return o > 0 ? 0 : -1;
}

static int copy_result(const char *path, unsigned char *out, size_t cap) {
    size_t n = strlen(path);
    if (n == 0 || n > cap) return -1;
    memcpy(out, path, n);
    return (int)n;
}

/* Returns path length, 0 for cancel, -1 when the portal is unavailable. */
static int portal_choose(int directory, const char *title, const char *exts, unsigned char *out, size_t cap) {
    pthread_once(&dbus_once, load_dbus_api);
    if (!dbus_api.ready) return -1;
    DBusError err;
    dbus_api.error_init(&err);
    void *conn = dbus_api.bus_get_private(BL_DBUS_BUS_SESSION, &err);
    if (conn == NULL || dbus_api.error_is_set(&err)) {
        if (dbus_api.error_is_set(&err)) dbus_api.error_free(&err);
        if (conn != NULL) { dbus_api.close(conn); dbus_api.unref(conn); }
        return -1;
    }
    dbus_api.set_exit_on_disconnect(conn, 0);
    const char *unique = dbus_api.bus_get_unique_name(conn);
    if (unique == NULL) { dbus_api.close(conn); dbus_api.unref(conn); return -1; }
    char sender[128];
    size_t si = 0;
    for (const char *u = unique[0] == ':' ? unique + 1 : unique; *u != '\0' && si + 1 < sizeof(sender); u++) {
        sender[si++] = (*u == '.') ? '_' : *u;
    }
    sender[si] = '\0';
    char token[64];
    snprintf(token, sizeof(token), "bloodline_%d_%llu", (int)getpid(), (unsigned long long)monotonic_ns());
    char request[320];
    snprintf(request, sizeof(request), "/org/freedesktop/portal/desktop/request/%s/%s", sender, token);
    char match[512];
    snprintf(match, sizeof(match), "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='%s'", request);
    dbus_api.bus_add_match(conn, match, &err);
    if (dbus_api.error_is_set(&err)) {
        dbus_api.error_free(&err);
        dbus_api.close(conn); dbus_api.unref(conn);
        return -1;
    }

    void *msg = dbus_api.message_new_method_call("org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
                                                 "org.freedesktop.portal.FileChooser", "OpenFile");
    if (msg == NULL) { dbus_api.close(conn); dbus_api.unref(conn); return -1; }
    DBusMessageIter it, opts;
    dbus_api.iter_init_append(msg, &it);
    const char *parent = "";
    const char *accept = directory ? "Choose" : "Open";
    dbus_api.iter_append_basic(&it, BL_DBUS_TYPE_STRING, &parent);
    dbus_api.iter_append_basic(&it, BL_DBUS_TYPE_STRING, &title);
    dbus_api.iter_open_container(&it, BL_DBUS_TYPE_ARRAY, "{sv}", &opts);
    dict_string(&opts, "handle_token", token);
    dict_bool(&opts, "modal", 1);
    dict_bool(&opts, "multiple", 0);
    dict_string(&opts, "accept_label", accept);
    if (directory) dict_bool(&opts, "directory", 1);
    else if (exts != NULL && exts[0] != '\0') dict_filters(&opts, exts);
    dbus_api.iter_close_container(&it, &opts);

    void *reply = dbus_api.send_block(conn, msg, 10000, &err);
    dbus_api.message_unref(msg);
    if (reply == NULL || dbus_api.error_is_set(&err)) {
        if (dbus_api.error_is_set(&err)) dbus_api.error_free(&err);
        if (reply != NULL) dbus_api.message_unref(reply);
        dbus_api.close(conn); dbus_api.unref(conn);
        return -1;
    }
    dbus_api.message_unref(reply);

    int result = -1;
    for (;;) {
        if (!dbus_api.read_write(conn, 1000)) break; /* disconnected */
        void *m;
        while ((m = dbus_api.pop_message(conn)) != NULL) {
            if (dbus_api.message_get_type(m) == BL_DBUS_MESSAGE_TYPE_SIGNAL &&
                dbus_api.message_is_signal(m, "org.freedesktop.portal.Request", "Response") &&
                dbus_api.message_has_path(m, request)) {
                DBusMessageIter ri;
                result = 0;
                if (dbus_api.iter_init(m, &ri) && dbus_api.iter_get_arg_type(&ri) == BL_DBUS_TYPE_UINT32) {
                    dbus_uint32_t code = 2;
                    dbus_api.iter_get_basic(&ri, &code);
                    if (code == 0 && dbus_api.iter_next(&ri) && dbus_api.iter_get_arg_type(&ri) == BL_DBUS_TYPE_ARRAY) {
                        DBusMessageIter di;
                        dbus_api.iter_recurse(&ri, &di);
                        while (dbus_api.iter_get_arg_type(&di) == BL_DBUS_TYPE_DICT_ENTRY) {
                            DBusMessageIter ent, var;
                            dbus_api.iter_recurse(&di, &ent);
                            const char *key = NULL;
                            if (dbus_api.iter_get_arg_type(&ent) == BL_DBUS_TYPE_STRING) dbus_api.iter_get_basic(&ent, &key);
                            dbus_api.iter_next(&ent);
                            if (key != NULL && strcmp(key, "uris") == 0 && dbus_api.iter_get_arg_type(&ent) == BL_DBUS_TYPE_VARIANT) {
                                dbus_api.iter_recurse(&ent, &var);
                                if (dbus_api.iter_get_arg_type(&var) == BL_DBUS_TYPE_ARRAY) {
                                    DBusMessageIter ui;
                                    dbus_api.iter_recurse(&var, &ui);
                                    int t = dbus_api.iter_get_arg_type(&ui);
                                    if (t == BL_DBUS_TYPE_STRING || t == BL_DBUS_TYPE_OBJECT_PATH) {
                                        const char *uri = NULL;
                                        dbus_api.iter_get_basic(&ui, &uri);
                                        char local[4096];
                                        if (uri != NULL && uri_to_path(uri, local, sizeof(local)) == 0) {
                                            result = copy_result(local, out, cap);
                                        }
                                    }
                                }
                            }
                            dbus_api.iter_next(&di);
                        }
                    } else if (code == 1) {
                        result = 0;
                    } else {
                        result = code == 0 ? 0 : -1;
                    }
                }
                dbus_api.message_unref(m);
                dbus_api.close(conn); dbus_api.unref(conn);
                return result;
            }
            dbus_api.message_unref(m);
        }
    }
    dbus_api.close(conn); dbus_api.unref(conn);
    return -1;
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

/* Runs a dialog program and captures stdout. Returns exit code, or -1 on failure. */
static int run_capture(char *const argv[], char *out, size_t cap) {
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    size_t got = 0;
    while (got + 1 < cap) {
        ssize_t n = read(fds[0], out + got, cap - 1 - got);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) break;
        got += (size_t)n;
    }
    out[got] = '\0';
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static void trim_newlines(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = '\0';
}

/* Returns path length, 0 cancel, -1 unavailable. */
static int fallback_choose(int directory, const char *title, const char *exts, unsigned char *out, size_t cap) {
    char exe[4096];
    char buf[8192];
    if (exe_in_path("zenity", exe, sizeof(exe))) {
        char filter[512];
        filter[0] = '\0';
        if (!directory && exts != NULL && exts[0] != '\0') {
            size_t o = 0;
            const char *p = exts;
            snprintf(filter, sizeof(filter), "--file-filter=Supported files");
            o = strlen(filter);
            while (*p != '\0' && o + 20 < sizeof(filter)) {
                const char *end = strchr(p, '\n');
                size_t n = end ? (size_t)(end - p) : strlen(p);
                if (n > 0 && n < 16) {
                    filter[o++] = ' ';
                    filter[o++] = '*';
                    filter[o++] = '.';
                    memcpy(filter + o, p, n);
                    o += n;
                    filter[o] = '\0';
                }
                if (end == NULL) break;
                p = end + 1;
            }
        }
        char t[512];
        snprintf(t, sizeof(t), "--title=%s", title);
        char *argv[8];
        int a = 0;
        argv[a++] = exe;
        argv[a++] = "--file-selection";
        if (directory) argv[a++] = "--directory";
        argv[a++] = t;
        if (filter[0] != '\0') argv[a++] = filter;
        argv[a] = NULL;
        int rc = run_capture(argv, buf, sizeof(buf));
        if (rc == 0) { trim_newlines(buf); return copy_result(buf, out, cap); }
        if (rc == 1) return 0;
        return -1;
    }
    if (exe_in_path("kdialog", exe, sizeof(exe))) {
        char *argv[8];
        int a = 0;
        argv[a++] = exe;
        argv[a++] = "--title";
        argv[a++] = (char *)title;
        if (directory) {
            argv[a++] = "--getexistingdirectory";
            argv[a++] = ".";
        } else {
            argv[a++] = "--getopenfilename";
            argv[a++] = ".";
        }
        argv[a] = NULL;
        int rc = run_capture(argv, buf, sizeof(buf));
        if (rc == 0) { trim_newlines(buf); return copy_result(buf, out, cap); }
        if (rc == 1) return 0;
        return -1;
    }
    return -1;
}

/* kind: 0 file, 1 folder. Returns path length, 0 cancel, -1 unavailable. */
int32_t bl_linux_dialog_open(uint32_t kind, const unsigned char *title, size_t title_n,
                             const unsigned char *exts, size_t exts_n,
                             unsigned char *out, size_t out_cap) {
    char t[512], e[512];
    if (out == NULL || out_cap == 0) return -1;
    t[0] = '\0';
    e[0] = '\0';
    if (title != NULL && title_n > 0 && title_n < sizeof(t)) { memcpy(t, title, title_n); t[title_n] = '\0'; }
    if (exts != NULL && exts_n > 0 && exts_n < sizeof(e)) { memcpy(e, exts, exts_n); e[exts_n] = '\0'; }
    if (t[0] == '\0') snprintf(t, sizeof(t), "Bloodline");
    const char *script = getenv("BLOODLINE_DIALOG_RESULT");
    if (script != NULL && script[0] != '\0') {
        if (strcmp(script, "cancel") == 0) return 0;
        if (strcmp(script, "unavailable") == 0) return -1;
        return copy_result(script, out, out_cap);
    }
    int directory = kind == 1;
    if (have_display()) {
        int r = portal_choose(directory, t, e, out, out_cap);
        if (r >= 0) return r;
        r = fallback_choose(directory, t, e, out, out_cap);
        if (r >= 0) return r;
    }
    return -1;
}
