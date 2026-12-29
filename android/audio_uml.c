/*
 * Sound driver wrapper for the ReDroid guest. ReDroid's own driver only pretends
 * to play. This sends the same samples to the host through /dev/uml-audio, whose
 * buffer empties as the phone plays them, so the phone's clock sets the pace.
 */
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* 93 ms in the pipe, about 100 ms in the app and a little in the phone. */
enum { RATE = 44100, STEREO = 3, PCM16 = 1, FRAME = 4, PERIOD = 2048 * FRAME, LATENCY_MS = 220 };
#define LOG(...) __android_log_print(ANDROID_LOG_ERROR, "audio-uml", __VA_ARGS__)

/* The start of hardware.h's and audio.h's structures, unchanged from Android 12 to 16. */
struct module {
    uint32_t tag;
    uint16_t module_version, hal_version;
    const char *id, *name, *author;
    const struct methods { int (*open)(const struct module *, const char *, void **); } *methods;
    void *dso;
    uint64_t reserved[32 - 7];
};
struct stream {
    uint32_t (*get_sample_rate)(const struct stream *);
    void *set_sample_rate;
    size_t (*get_buffer_size)(const struct stream *);
    uint32_t (*get_channels)(const struct stream *);
    uint32_t (*get_format)(const struct stream *);
    void *others[9];
    uint32_t (*get_latency)(const struct stream *);
    void *set_volume;
    ssize_t (*write)(struct stream *, const void *, size_t);
};
struct device {
    uint32_t tag, version;
    uint8_t common[120 - 8];
    void *others[11];
    int (*open_output)(struct device *, int, uint32_t, uint32_t, void *, struct stream **, const char *);
};
_Static_assert(sizeof(struct module) == 248 && offsetof(struct stream, write) == 128 &&
               offsetof(struct device, open_output) == 208, "HAL layout");

static int (*original_open)(struct device *, int, uint32_t, uint32_t, void *, struct stream **,
                            const char *);
static ssize_t (*original_write)(struct stream *, const void *, size_t);
static int sound = -1;

static size_t get_buffer_size(const struct stream *s) {
    (void)s;
    return PERIOD;
}

static uint32_t get_latency(const struct stream *s) {
    (void)s;
    return LATENCY_MS;
}

/* Waits for room like a sound card would, unless the host has stopped playing. */
static ssize_t write_sound(struct stream *s, const void *data, size_t size) {
    static int stalled;
    const struct timespec wait = {0, 4000000};
    size_t done = 0;
    for (int tries = 0; done < size;) {
        ssize_t n = write(sound, (const char *)data + done, size - done);
        if (n > 0) {
            done += n;
            tries = stalled = 0;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && errno == EAGAIN && !stalled && ++tries < 125) {
            nanosleep(&wait, NULL);
        } else {
            /* Keep time without the host, and try it again on each write. */
            stalled = 1;
            return original_write(s, data, size);
        }
    }
    return size;
}

static int open_output(struct device *device, int handle, uint32_t devices, uint32_t flags,
                       void *config, struct stream **out, const char *address) {
    int status = original_open(device, handle, devices, flags, config, out, address);
    if (status) return status;
    struct stream *s = *out;
    if (s->get_sample_rate(s) != RATE || s->get_channels(s) != STEREO || s->get_format(s) != PCM16) {
        LOG("unexpected format: %u Hz, channels %x, format %x", s->get_sample_rate(s),
            s->get_channels(s), s->get_format(s));
        return 0;
    }
    original_write = s->write;
    s->write = write_sound;
    s->get_buffer_size = get_buffer_size;
    s->get_latency = get_latency;
    return 0;
}

static int open_device(const struct module *self, const char *name, void **out) {
    (void)self;
    void *so = dlopen("/vendor/lib64/hw/audio.primary.default.so", RTLD_NOW);
    const struct module *original = so ? dlsym(so, "HMI") : NULL;
    if (!original) {
        LOG("cannot load ReDroid's sound driver: %s", dlerror());
        return -ENOENT;
    }
    int status = original->methods->open(original, name, out);
    if (status) return status;
    if (sound < 0) sound = open("/dev/uml-audio", O_WRONLY | O_CLOEXEC);
    if (sound < 0) {
        LOG("cannot open /dev/uml-audio: %s", strerror(errno));
        return 0;
    }
    struct device *device = *out;
    original_open = device->open_output;
    device->open_output = open_output;
    return 0;
}

static const struct methods methods = {open_device};
__attribute__((visibility("default"))) struct module HMI = {
    .tag = 'H' << 24 | 'W' << 16 | 'M' << 8 | 'T', .module_version = 1,
    .id = "audio", .name = "UML sound", .author = "uml-android", .methods = &methods,
};
