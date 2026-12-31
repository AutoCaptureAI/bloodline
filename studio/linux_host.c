#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t cpu_last_total;
static uint64_t cpu_last_idle;
static uint64_t cpu_last_ns;
static uint64_t cpu_cached_pct;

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
    if (memchr(bytes, '\0', n) != NULL) {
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

/* ---- Linux UI audio preview (PipeWire / PulseAudio via libpulse-simple) ---- */

#define BL_AUDIO_SLOTS 2
#define BL_PA_STREAM_PLAYBACK 1
#define BL_PA_SAMPLE_S16LE 3
#define BL_PA_SAMPLE_FLOAT32LE 5
#define BL_PA_SAMPLE_S32LE 7
#define BL_PA_SAMPLE_S24LE 9

typedef struct {
    int format;
    uint32_t rate;
    uint8_t channels;
} bl_pa_sample_spec;

typedef struct {
    uint32_t maxlength;
    uint32_t tlength;
    uint32_t prebuf;
    uint32_t minreq;
    uint32_t fragsize;
} bl_pa_buffer_attr;

typedef void *(*fn_pa_simple_new)(const char *server, const char *name, int dir, const char *dev,
                                  const char *stream_name, const bl_pa_sample_spec *ss,
                                  const void *map, const bl_pa_buffer_attr *attr, int *error);
typedef int (*fn_pa_simple_write)(void *s, const void *data, size_t bytes, int *error);
typedef int (*fn_pa_simple_flush)(void *s, int *error);
typedef uint64_t (*fn_pa_simple_get_latency)(void *s, int *error);
typedef void (*fn_pa_simple_free)(void *s);

typedef struct {
    int ready;
    void *dl;
    fn_pa_simple_new simple_new;
    fn_pa_simple_write simple_write;
    fn_pa_simple_flush simple_flush;
    fn_pa_simple_get_latency simple_get_latency;
    fn_pa_simple_free simple_free;
} bl_pa_api;

static bl_pa_api pa_api;
static pthread_once_t pa_once = PTHREAD_ONCE_INIT;

static void load_pulse_api(void) {
    void *dl = dlopen("libpulse-simple.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (dl == NULL) {
        return;
    }
    fn_pa_simple_new fn_new = (fn_pa_simple_new)dlsym(dl, "pa_simple_new");
    fn_pa_simple_write fn_write = (fn_pa_simple_write)dlsym(dl, "pa_simple_write");
    fn_pa_simple_flush fn_flush = (fn_pa_simple_flush)dlsym(dl, "pa_simple_flush");
    fn_pa_simple_get_latency fn_lat = (fn_pa_simple_get_latency)dlsym(dl, "pa_simple_get_latency");
    fn_pa_simple_free fn_free = (fn_pa_simple_free)dlsym(dl, "pa_simple_free");
    if (!fn_new || !fn_write || !fn_flush || !fn_lat || !fn_free) {
        dlclose(dl);
        return;
    }
    pa_api.dl = dl;
    pa_api.simple_new = fn_new;
    pa_api.simple_write = fn_write;
    pa_api.simple_flush = fn_flush;
    pa_api.simple_get_latency = fn_lat;
    pa_api.simple_free = fn_free;
    pa_api.ready = 1;
}

typedef struct {
    uint32_t rate;
    uint16_t channels;
    uint16_t block_align;
    int pa_format;
    uint64_t data_offset;
    uint64_t data_size;
    uint64_t total_frames;
} bl_wav_info;

static uint16_t rd_u16_le(const unsigned char *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32_le(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int read_exact(int fd, unsigned char *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, buf + got, n - got);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int parse_wav_file(const char *path, bl_wav_info *out) {
    memset(out, 0, sizeof(*out));
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 44) {
        close(fd);
        return -1;
    }
    uint64_t file_size = (uint64_t)st.st_size;
    unsigned char hdr[12];
    if (read_exact(fd, hdr, 12) != 0 || memcmp(hdr, "RIFF", 4) != 0 ||
        memcmp(hdr + 8, "WAVE", 4) != 0) {
        close(fd);
        return -1;
    }
    int have_fmt = 0;
    int have_data = 0;
    uint64_t pos = 12;
    while (pos + 8 <= file_size) {
        unsigned char ch[8];
        if (lseek(fd, (off_t)pos, SEEK_SET) < 0 || read_exact(fd, ch, 8) != 0) {
            break;
        }
        uint32_t size = rd_u32_le(ch + 4);
        uint64_t body_pos = pos + 8;
        if (body_pos > file_size) {
            break;
        }
        uint64_t avail = file_size - body_pos;
        uint64_t clamped = size <= avail ? (uint64_t)size : avail;
        if (memcmp(ch, "fmt ", 4) == 0 && clamped >= 16) {
            unsigned char fmt[40];
            size_t to_read = clamped >= 40 ? 40 : 16;
            if (read_exact(fd, fmt, to_read) != 0) {
                break;
            }
            uint16_t audio_fmt = rd_u16_le(fmt + 0);
            uint16_t channels = rd_u16_le(fmt + 2);
            uint32_t rate = rd_u32_le(fmt + 4);
            uint16_t block_align = rd_u16_le(fmt + 12);
            uint16_t bits = rd_u16_le(fmt + 14);
            if (audio_fmt == 0xFFFE && to_read >= 40) {
                audio_fmt = rd_u16_le(fmt + 24);
            }
            int pa_fmt = -1;
            if (audio_fmt == 1) {
                if (bits == 16) pa_fmt = BL_PA_SAMPLE_S16LE;
                else if (bits == 24) pa_fmt = BL_PA_SAMPLE_S24LE;
                else if (bits == 32) pa_fmt = BL_PA_SAMPLE_S32LE;
            } else if (audio_fmt == 3 && bits == 32) {
                pa_fmt = BL_PA_SAMPLE_FLOAT32LE;
            }
            if (pa_fmt >= 0 && rate >= 8000 && rate <= 384000 && channels >= 1 && channels <= 8 &&
                block_align == (uint16_t)(channels * (bits / 8))) {
                out->rate = rate;
                out->channels = channels;
                out->block_align = block_align;
                out->pa_format = pa_fmt;
                have_fmt = 1;
            }
        } else if (memcmp(ch, "data", 4) == 0 && clamped > 0) {
            out->data_offset = body_pos;
            out->data_size = clamped;
            have_data = 1;
        }
        if (have_fmt && have_data) {
            break;
        }
        uint64_t step = (uint64_t)size + ((uint64_t)size & 1ull);
        if (body_pos + step <= pos) {
            break;
        }
        pos = body_pos + step;
    }
    close(fd);
    if (!have_fmt || !have_data || out->block_align == 0 || out->data_size < out->block_align) {
        return -1;
    }
    out->total_frames = out->data_size / out->block_align;
    return out->total_frames > 0 ? 0 : -1;
}

typedef struct {
    pthread_mutex_t lock;
    int loaded;
    char path[4096];
    bl_wav_info info;

    int thread_active;
    pthread_t thread;
    int play_fd;
    void *pa;
    uint64_t start_sample;
    uint32_t active_rate;

    _Atomic int playing;
    _Atomic int stop_flag;
    _Atomic uint64_t frames_written;
    _Atomic uint64_t latency_us;
    _Atomic uint64_t last_write_ns;
} bl_audio_slot;

static bl_audio_slot audio_slots[BL_AUDIO_SLOTS] = {
    {.lock = PTHREAD_MUTEX_INITIALIZER, .play_fd = -1},
    {.lock = PTHREAD_MUTEX_INITIALIZER, .play_fd = -1},
};

static pthread_once_t audio_atexit_once = PTHREAD_ONCE_INIT;

void bl_linux_audio_stop(uint32_t slot);

static void audio_shutdown_all(void) {
    bl_linux_audio_stop(0);
    bl_linux_audio_stop(1);
}

static void register_audio_atexit(void) { atexit(audio_shutdown_all); }

static void *audio_worker(void *arg) {
    bl_audio_slot *s = (bl_audio_slot *)arg;
    int fd = s->play_fd;
    void *pa = s->pa;
    uint32_t rate = s->info.rate;
    uint16_t align = s->info.block_align;
    uint64_t remaining_frames =
        s->start_sample < s->info.total_frames ? (s->info.total_frames - s->start_sample) : 0;

    uint32_t chunk_frames = rate / 100u;
    if (chunk_frames < 128u) chunk_frames = 128u;
    if (chunk_frames > 2048u) chunk_frames = 2048u;
    size_t buf_bytes = (size_t)chunk_frames * (size_t)align;
    unsigned char *buf = (unsigned char *)malloc(buf_bytes);

    int flushed = 0;
    if (buf != NULL) {
        while (remaining_frames > 0 && !atomic_load_explicit(&s->stop_flag, memory_order_acquire)) {
            uint64_t want_frames = remaining_frames < chunk_frames ? remaining_frames : chunk_frames;
            size_t want_bytes = (size_t)want_frames * (size_t)align;
            ssize_t n = read(fd, buf, want_bytes);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (n == 0) {
                break;
            }
            size_t usable = ((size_t)n / (size_t)align) * (size_t)align;
            if (usable == 0) {
                break;
            }
            int err = 0;
            if (pa_api.simple_write(pa, buf, usable, &err) < 0) {
                break;
            }
            uint64_t got_frames = (uint64_t)(usable / (size_t)align);
            remaining_frames -= got_frames;
            atomic_fetch_add_explicit(&s->frames_written, got_frames, memory_order_release);
            uint64_t lat = pa_api.simple_get_latency(pa, &err);
            if (lat != (uint64_t)-1) {
                atomic_store_explicit(&s->latency_us, lat, memory_order_release);
            }
            atomic_store_explicit(&s->last_write_ns, monotonic_ns(), memory_order_release);
        }
        free(buf);
    }

    if (atomic_load_explicit(&s->stop_flag, memory_order_acquire)) {
        int err = 0;
        pa_api.simple_flush(pa, &err);
        flushed = 1;
    } else {
        /* Wait briefly for buffered tail to finish playing, still responsive to stop. */
        int err = 0;
        uint64_t lat = pa_api.simple_get_latency(pa, &err);
        uint64_t wait_us = (lat != (uint64_t)-1 && lat < 500000ull) ? lat : 40000ull;
        uint64_t deadline = monotonic_ns() + wait_us * 1000ull;
        while (monotonic_ns() < deadline) {
            if (atomic_load_explicit(&s->stop_flag, memory_order_acquire)) {
                pa_api.simple_flush(pa, &err);
                flushed = 1;
                break;
            }
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }
    }
    (void)flushed;

    pa_api.simple_free(pa);
    close(fd);
    s->pa = NULL;
    s->play_fd = -1;
    atomic_store_explicit(&s->playing, 0, memory_order_release);
    return NULL;
}

static void stop_slot_locked(bl_audio_slot *s, int clear_loaded) {
    atomic_store_explicit(&s->stop_flag, 1, memory_order_release);
    if (s->thread_active) {
        pthread_join(s->thread, NULL);
        s->thread_active = 0;
    }
    atomic_store_explicit(&s->playing, 0, memory_order_release);
    atomic_store_explicit(&s->frames_written, 0, memory_order_release);
    atomic_store_explicit(&s->latency_us, 0, memory_order_release);
    atomic_store_explicit(&s->last_write_ns, 0, memory_order_release);
    if (clear_loaded) {
        s->loaded = 0;
        s->path[0] = '\0';
        memset(&s->info, 0, sizeof(s->info));
    }
}

void bl_linux_audio_stop(uint32_t slot) {
    if (slot >= BL_AUDIO_SLOTS) {
        return;
    }
    bl_audio_slot *s = &audio_slots[slot];
    pthread_mutex_lock(&s->lock);
    stop_slot_locked(s, 1);
    pthread_mutex_unlock(&s->lock);
}

uint32_t bl_linux_audio_open(uint32_t slot, const unsigned char *bytes, size_t n) {
    if (slot >= BL_AUDIO_SLOTS) {
        return 0;
    }
    char path[4096];
    if (copy_path(bytes, n, path, sizeof(path)) != 0) {
        return 0;
    }
    bl_wav_info info;
    if (parse_wav_file(path, &info) != 0) {
        return 0;
    }
    bl_audio_slot *s = &audio_slots[slot];
    pthread_mutex_lock(&s->lock);
    stop_slot_locked(s, 1);
    memcpy(s->path, path, strlen(path) + 1u);
    s->info = info;
    s->loaded = 1;
    pthread_mutex_unlock(&s->lock);
    return info.rate;
}

int32_t bl_linux_audio_start(uint32_t slot, uint64_t sample) {
    if (slot >= BL_AUDIO_SLOTS) {
        return 0;
    }
    pthread_once(&pa_once, load_pulse_api);
    pthread_once(&audio_atexit_once, register_audio_atexit);
    if (!pa_api.ready) {
        return 0;
    }
    bl_audio_slot *s = &audio_slots[slot];
    pthread_mutex_lock(&s->lock);
    stop_slot_locked(s, 0);
    if (!s->loaded || sample >= s->info.total_frames || s->info.rate == 0) {
        pthread_mutex_unlock(&s->lock);
        return 0;
    }
    int fd = open(s->path, O_RDONLY);
    if (fd < 0) {
        pthread_mutex_unlock(&s->lock);
        return 0;
    }
    off_t seek_pos = (off_t)(s->info.data_offset + sample * (uint64_t)s->info.block_align);
    if (lseek(fd, seek_pos, SEEK_SET) < 0) {
        close(fd);
        pthread_mutex_unlock(&s->lock);
        return 0;
    }

    bl_pa_sample_spec ss;
    ss.format = s->info.pa_format;
    ss.rate = s->info.rate;
    ss.channels = (uint8_t)s->info.channels;

    uint32_t target_bytes = (s->info.rate / 25u) * (uint32_t)s->info.block_align;
    if (target_bytes < (uint32_t)s->info.block_align * 256u) {
        target_bytes = (uint32_t)s->info.block_align * 256u;
    }
    bl_pa_buffer_attr attr;
    attr.maxlength = (uint32_t)-1;
    attr.tlength = target_bytes;
    attr.prebuf = (uint32_t)-1;
    attr.minreq = (uint32_t)-1;
    attr.fragsize = (uint32_t)-1;

    int err = 0;
    const char *stream_name = slot == 0 ? "Studio Preview" : "Media Monitor";
    void *pa = pa_api.simple_new(NULL, "Bloodline", BL_PA_STREAM_PLAYBACK, NULL, stream_name, &ss,
                                 NULL, &attr, &err);
    if (pa == NULL) {
        close(fd);
        pthread_mutex_unlock(&s->lock);
        return 0;
    }

    s->play_fd = fd;
    s->pa = pa;
    s->start_sample = sample;
    s->active_rate = s->info.rate;
    atomic_store_explicit(&s->stop_flag, 0, memory_order_release);
    atomic_store_explicit(&s->frames_written, 0, memory_order_release);
    atomic_store_explicit(&s->latency_us, 0, memory_order_release);
    atomic_store_explicit(&s->last_write_ns, monotonic_ns(), memory_order_release);
    atomic_store_explicit(&s->playing, 1, memory_order_release);

    if (pthread_create(&s->thread, NULL, audio_worker, s) != 0) {
        atomic_store_explicit(&s->playing, 0, memory_order_release);
        pa_api.simple_free(pa);
        close(fd);
        s->pa = NULL;
        s->play_fd = -1;
        pthread_mutex_unlock(&s->lock);
        return 0;
    }
    s->thread_active = 1;
    pthread_mutex_unlock(&s->lock);
    return 1;
}

int64_t bl_linux_audio_position_us(uint32_t slot) {
    if (slot >= BL_AUDIO_SLOTS) {
        return -1;
    }
    bl_audio_slot *s = &audio_slots[slot];
    if (!atomic_load_explicit(&s->playing, memory_order_acquire)) {
        return -1;
    }
    uint32_t rate = s->active_rate;
    if (rate == 0) {
        return -1;
    }
    uint64_t start_us = (s->start_sample * 1000000ull) / (uint64_t)rate;
    uint64_t written = atomic_load_explicit(&s->frames_written, memory_order_acquire);
    uint64_t written_us = (written * 1000000ull) / (uint64_t)rate;
    uint64_t lat_us = atomic_load_explicit(&s->latency_us, memory_order_acquire);
    uint64_t played_delta = written_us > lat_us ? (written_us - lat_us) : 0ull;

    uint64_t last_ns = atomic_load_explicit(&s->last_write_ns, memory_order_acquire);
    uint64_t now_ns = monotonic_ns();
    uint64_t interp_us = 0;
    if (last_ns != 0 && now_ns > last_ns) {
        interp_us = (now_ns - last_ns) / 1000ull;
        if (interp_us > 20000ull) {
            interp_us = 20000ull;
        }
    }
    return (int64_t)(start_us + played_delta + interp_us);
}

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
