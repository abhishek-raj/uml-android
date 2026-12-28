/*
 * Display driver wrapper for the ReDroid guest. ReDroid's own hwcomposer never
 * puts the layers on screen together. This does, and hands each frame to the
 * host through /dev/uml-display. Simple layers are copied or blended here, which
 * is much cheaper than Android's software OpenGL. Android draws the rest.
 */
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { WIDTH = 480, HEIGHT = 800, FRAME_SIZE = WIDTH * HEIGHT * 4, PAGE = 4096 };
enum { FRAMEBUFFER, OVERLAY, BACKGROUND, FRAMEBUFFER_TARGET };
enum { SKIP_LAYER = 1, BLEND_NONE = 0x100, BLEND_PREMULTIPLIED = 0x105, GRALLOC_MAGIC = 0x3141592 };
enum { GBM_MAGIC = 0x60585350, FORMAT_RGBA = 1, FORMAT_RGBX = 2, READ_OFTEN = 3 };
#define LOG(...) __android_log_print(ANDROID_LOG_ERROR, "hwcomposer-uml", __VA_ARGS__)

/* The parts used here of hardware.h, hwcomposer.h and gralloc's private handle. */
struct module {
    uint32_t tag;
    uint16_t module_version, hal_version;
    const char *id, *name, *author;
    const struct methods { int (*open)(const struct module *, const char *, void **); } *methods;
    void *dso;
    uint64_t reserved[32 - 7];
};
struct buffer {
    int version, fds, ints, fd, magic, flags;
    unsigned size, offset;
    const uint8_t *base;
};
/* The start of gbm_gralloc's private handle, for buffers on the GPU. */
struct gpu_buffer {
    int version, fds, ints, fd, magic, handle_version;
    unsigned width, height, format, usage, stride;
};
struct gralloc {
    struct module common;
    int (*add)(const struct gralloc *, const void *);
    int (*remove)(const struct gralloc *, const void *);
    int (*lock)(const struct gralloc *, const void *, int, int, int, int, int, void **);
    int (*unlock)(const struct gralloc *, const void *);
};
struct layer {
    int32_t type;
    uint32_t hints, flags;
    const struct buffer *buffer;
    uint32_t transform;
    int32_t blending;
    int32_t crop[4];
    int32_t frame[4];
    size_t visible[2];
    int acquire_fence, release_fence;
    uint8_t rest[120 - 88]; /* unused before version 1.2 */
};
struct contents {
    int retire_fence;
    void *output[2];
    uint32_t flags;
    size_t count;
    struct layer layers[];
};
struct composer {
    uint32_t tag, version;
    uint8_t common[120 - 8];
    int (*prepare)(struct composer *, size_t, struct contents **);
    int (*set)(struct composer *, size_t, struct contents **);
};
_Static_assert(sizeof(struct module) == 248 && offsetof(struct buffer, base) == 32 &&
               sizeof(struct layer) == 120 &&
               offsetof(struct layer, acquire_fence) == 80 && offsetof(struct contents, layers) == 40, "HAL layout");

static int (*original_set)(struct composer *, size_t, struct contents **);
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static uint32_t staging[WIDTH * HEIGHT];
static int pending, streaming;
static int display = -1;

/* Sends the pending frame if the host has asked for one. */
static void publish(void) {
    char requested = 0;
    if (!pending || (!streaming && (read(display, &requested, 1) != 1 || !requested))) return;
    ssize_t written;
    do {
        written = write(display, staging, FRAME_SIZE);
    } while (written < 0 && errno == EINTR);
    if (written == FRAME_SIZE) pending = 0;
    else if (errno != EAGAIN) {
        LOG("cannot send a frame: %s", strerror(errno));
        pending = 0;
    }
}

/* Covers frames that finished before the host was ready for them. */
static void *sender(void *unused) {
    (void)unused;
    pthread_mutex_lock(&lock);
    for (unsigned waits = 0;;) {
        if (!pending) {
            waits = 0;
            pthread_cond_wait(&changed, &lock);
            continue;
        }
        /* Nobody is watching if this takes long, so check less often. */
        struct timespec delay = {0, waits++ < 100 ? 1000000 : 50000000};
        pthread_mutex_unlock(&lock);
        nanosleep(&delay, NULL);
        pthread_mutex_lock(&lock);
        publish();
    }
    return NULL;
}

/* Copies a finished frame from the GPU. Android composed it, so it covers the screen. */
static int copy_gpu(const struct buffer *handle) {
    static const struct gralloc *gralloc;
    static int reported;
    const struct gpu_buffer *b = (const void *)handle;
    if (!gralloc) {
        void *so = dlopen("/vendor/lib64/hw/gralloc.gbm.so", RTLD_NOW);
        gralloc = so ? dlsym(so, "HMI") : NULL;
    }
    void *mapped = NULL;
    int status = -EINVAL;
    if (gralloc && b->width == WIDTH && b->height == HEIGHT && b->stride >= WIDTH * 4 &&
        (b->format == FORMAT_RGBA || b->format == FORMAT_RGBX))
        status = gralloc->lock(gralloc, b, READ_OFTEN, 0, 0, WIDTH, HEIGHT, &mapped);
    if (status || !mapped) {
        if (!reported++)
            LOG("cannot read GPU buffer %ux%u format %u stride %u: %d", b->width, b->height,
                b->format, b->stride, status);
        return 0;
    }
    for (int y = 0; y < HEIGHT; ++y)
        memcpy(staging + y * WIDTH, (const uint8_t *)mapped + (size_t)y * b->stride, WIDTH * 4);
    gralloc->unlock(gralloc, b);
    return 1;
}

static const uint8_t *pixels(const struct layer *l, size_t size) {
    const struct buffer *b = l->buffer;
    return b && b->magic == GRALLOC_MAGIC && b->base && b->size >= size ? b->base : NULL;
}

/*
 * Buffers don't carry their format or row length. Accept only unscaled
 * full-width layers whose size fits four bytes a pixel and 480 pixels a row.
 */
static int simple(const struct layer *l) {
    int top = l->frame[1], height = l->frame[3] - top;
    if (l->type > OVERLAY || l->flags & SKIP_LAYER || l->transform ||
        (l->blending != BLEND_NONE && l->blending != BLEND_PREMULTIPLIED) ||
        l->frame[0] || l->frame[2] != WIDTH || top < 0 || height <= 0 || l->frame[3] > HEIGHT ||
        l->crop[0] != 0 || l->crop[1] != 0 || l->crop[2] != WIDTH || l->crop[3] != height)
        return 0;
    size_t size = WIDTH * 4UL * height;
    return pixels(l, size) && l->buffer->size <= size + 2 * PAGE;
}

static int prepare(struct composer *device, size_t count, struct contents **displays) {
    (void)device;
    for (size_t d = 0; displays && d < count; ++d) {
        struct contents *screen = displays[d];
        int32_t type = OVERLAY;
        for (size_t i = 0; screen && i < screen->count; ++i)
            if (screen->layers[i].type != FRAMEBUFFER_TARGET && !simple(&screen->layers[i]))
                type = FRAMEBUFFER;
        for (size_t i = 0; screen && i < screen->count; ++i)
            if (screen->layers[i].type != FRAMEBUFFER_TARGET) screen->layers[i].type = type;
    }
    return 0;
}

static uint32_t scale(uint32_t pixel, uint32_t by) {
    uint32_t odd = (pixel >> 8 & 0xff00ff) * by + 0x800080, even = (pixel & 0xff00ff) * by + 0x800080;
    return ((odd + (odd >> 8 & 0xff00ff)) & 0xff00ff00) | ((even + (even >> 8 & 0xff00ff)) >> 8 & 0xff00ff);
}

static void draw(const struct layer *l) {
    int height = l->frame[3] - l->frame[1];
    const uint32_t *from = (const uint32_t *)pixels(l, WIDTH * 4UL * height);
    uint32_t *to = staging + l->frame[1] * WIDTH;
    if (!from) return;
    if (l->blending == BLEND_NONE) {
        memcpy(to, from, WIDTH * 4UL * height);
        return;
    }
    for (int i = 0; i < WIDTH * height; ++i) {
        uint32_t pixel = from[i], alpha = pixel >> 24;
        to[i] = alpha == 255 ? pixel : pixel + scale(to[i], 255 - alpha);
    }
}

/* Combines the layers now, because their buffers may be freed afterwards. */
static int compose(const struct contents *screen) {
    const struct layer *target = NULL;
    int overlays = 0;
    for (size_t i = 0; i < screen->count; ++i) {
        const struct layer *l = &screen->layers[i];
        if (l->type == FRAMEBUFFER_TARGET) target = l;
        else if (l->type == OVERLAY) ++overlays;
        if (l->acquire_fence >= 0 && (l->type == OVERLAY || l->type == FRAMEBUFFER_TARGET)) {
            struct pollfd fence = {.fd = l->acquire_fence, .events = POLLIN};
            int result;
            do {
                result = poll(&fence, 1, 3000);
            } while (result < 0 && errno == EINTR);
            if (result != 1 || !(fence.revents & POLLIN) || (fence.revents & (POLLERR | POLLNVAL)))
                return 0;
        }
    }
    if (!overlays) {
        if (target && target->buffer && target->buffer->magic == GBM_MAGIC)
            return copy_gpu(target->buffer);
        const uint8_t *from = target ? pixels(target, FRAME_SIZE) : NULL;
        if (from) memcpy(staging, from, FRAME_SIZE);
        return from != NULL;
    }
    const struct layer *bottom = &screen->layers[0];
    if (bottom->blending != BLEND_NONE || bottom->frame[3] - bottom->frame[1] != HEIGHT)
        for (int i = 0; i < WIDTH * HEIGHT; ++i) staging[i] = 0xff000000;
    for (size_t i = 0; i < screen->count; ++i)
        if (screen->layers[i].type == OVERLAY) draw(&screen->layers[i]);
    return 1;
}

static int set(struct composer *device, size_t count, struct contents **displays) {
    if (count && displays && displays[0]) {
        pthread_mutex_lock(&lock);
        if (compose(displays[0])) pending = 1;
        publish();
        if (pending) pthread_cond_signal(&changed);
        pthread_mutex_unlock(&lock);
    }
    return original_set(device, count, displays); /* passes the fences on */
}

static int open_composer(const struct module *self, const char *name, void **device) {
    (void)self;
    void *so = dlopen("/vendor/lib64/hw/hwcomposer.redroid.so", RTLD_NOW);
    const struct module *original = so ? dlsym(so, "HMI") : NULL;
    if (!original) {
        LOG("cannot load ReDroid's hwcomposer: %s", dlerror());
        return -ENOENT;
    }
    int status = original->methods->open(original, name, device);
    if (status) return status;
    struct composer *composer = *device;
    if (composer->version >> 16 >= 0x102) { /* 1.2 adds layer transparency, 1.3 fractional crops */
        LOG("unexpected hwcomposer version %x", composer->version);
        return 0;
    }
    pthread_t thread;
    display = open("/dev/uml-display", O_RDWR | O_CLOEXEC);
    if (display < 0) {
        LOG("cannot open the shared display: %s", strerror(errno));
        return 0;
    }
    char mode;
    streaming = read(display, &mode, 1) == 1 && mode == 2;
    if (!streaming && (status = pthread_create(&thread, NULL, sender, NULL))) {
        LOG("cannot start: %s", strerror(status));
        close(display); /* GuestDisplay mirrors the screen if this isn't open */
    } else {
        if (!streaming) pthread_detach(thread);
        original_set = composer->set;
        composer->set = set;
        composer->prepare = prepare;
    }
    return 0;
}

static const struct methods methods = {open_composer};
__attribute__((visibility("default"))) struct module HMI = {
    .tag = 'H' << 24 | 'W' << 16 | 'M' << 8 | 'T', .module_version = 1,
    .id = "hwcomposer", .name = "UML display", .author = "uml-android", .methods = &methods,
};
