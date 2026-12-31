#define _POSIX_C_SOURCE 200809L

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
