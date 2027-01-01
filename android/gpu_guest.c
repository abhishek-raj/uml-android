/* Draws on the phone's GPU from inside the guest, through the kernel's virtio-gpu driver. */
#include <drm/drm.h>
#include <drm/virtgpu_drm.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "virgl_scene.h"

enum { FRAMES = 120, TRIPS = 500 };

struct object { uint32_t bo, resource; };

static int gpu;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void call(unsigned long request, void *data, const char *what) {
    int result;
    do result = ioctl(gpu, request, data); while (result < 0 && errno == EINTR);
    if (result) fail("%s: %s", what, strerror(errno));
}

static struct object create(uint32_t target, uint32_t format, uint32_t bind, uint32_t width,
                            uint32_t height, uint32_t bytes) {
    struct drm_virtgpu_resource_create args = {.target = target, .format = format, .bind = bind,
        .width = width, .height = height, .depth = 1, .array_size = 1, .size = bytes};
    call(DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &args, "create resource");
    return (struct object){args.bo_handle, args.res_handle};
}

static void submit(const struct object *objects, int count) {
    uint32_t handles[2];
    for (int i = 0; i < count; ++i) handles[i] = objects[i].bo;
    struct drm_virtgpu_execbuffer args = {.size = used * 4, .command = (uintptr_t)cmd,
        .bo_handles = (uintptr_t)handles, .num_bo_handles = count, .fence_fd = -1};
    used = 0;
    call(DRM_IOCTL_VIRTGPU_EXECBUFFER, &args, "send commands");
}

static void finish(struct object object) {
    struct drm_virtgpu_3d_wait args = {.handle = object.bo};
    call(DRM_IOCTL_VIRTGPU_WAIT, &args, "wait for the GPU");
}

static void read_back(struct object screen) {
    struct drm_virtgpu_3d_transfer_from_host args = {.bo_handle = screen.bo,
        .box = {.w = W, .h = H, .d = 1}};
    call(DRM_IOCTL_VIRTGPU_TRANSFER_FROM_HOST, &args, "read back");
    finish(screen);
}

int gpu_guest(int quick) {
    static double wall[FRAMES], sending[FRAMES], trip[TRIPS];
    const int trips = quick ? 20 : TRIPS, frames = quick ? 12 : FRAMES, copies = quick ? 2 : 20;
    if (quick) printf("probe: gpu quick sample, not a benchmark\n");
    gpu = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (gpu < 0) fail("no guest GPU: %s", strerror(errno));
    int three_d = 0;
    struct drm_virtgpu_getparam param = {VIRTGPU_PARAM_3D_FEATURES, (uintptr_t)&three_d};
    call(DRM_IOCTL_VIRTGPU_GETPARAM, &param, "query the GPU");
    if (!three_d) fail("the guest GPU has no 3D support");
    static uint8_t caps[4096];
    struct drm_virtgpu_get_caps get = {.cap_set_id = 2 /* VirGL 2 */, .cap_set_ver = 2,
        .addr = (uintptr_t)caps, .size = sizeof(caps)};
    call(DRM_IOCTL_VIRTGPU_GET_CAPS, &get, "read capabilities");
    uint32_t version;
    memcpy(&version, caps, sizeof(version));
    if (!version) fail("empty capabilities");

    struct object screen = create(TARGET_2D, BGRA, BIND_TARGET | BIND_SAMPLER, W, H, W * H * 4);
    struct object vertices = create(TARGET_BUFFER, R8, BIND_VERTEX, VERTEX_BYTES, 1, VERTEX_BYTES);
    struct object both[] = {screen, vertices};
    vertex_resource = vertices.resource;
    surface(screen.resource, BGRA);
    state();
    picture();
    submit(both, 2);
    finish(screen);
    struct drm_virtgpu_map map = {.handle = screen.bo};
    call(DRM_IOCTL_VIRTGPU_MAP, &map, "map the picture");
    uint32_t *pixels = mmap(NULL, W * H * 4, PROT_READ | PROT_WRITE, MAP_SHARED, gpu, map.offset);
    if (pixels == MAP_FAILED) fail("mmap: %s", strerror(errno));
    memset(pixels, 0, W * H * 4);
    read_back(screen);
    check("Guest drawing", pixels, W, 1);
    printf("probe: gpu picture correct\n");

    /* Another program's new context must not redirect this one's drawing. */
    clear(0, 0, 0);
    submit(both, 2);
    finish(screen);
    int first = gpu;
    gpu = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (gpu < 0) fail("second guest GPU context: %s", strerror(errno));
    create(TARGET_BUFFER, R8, BIND_VERTEX, 4096, 1, 4096);
    int second = gpu;
    gpu = first;
    picture();
    submit(both, 2);
    finish(screen);
    read_back(screen);
    check("Drawing beside another program", pixels, W, 1);
    close(second);

    for (int i = 0; i < trips; ++i) {
        double start = now();
        put(0);
        submit(&vertices, 1);
        finish(vertices);
        trip[i] = now() - start;
    }
    /* 8 MiB of no-ops arrives in 2,048 pieces. 20 MiB is refused without losing the GPU. */
    static uint32_t large[5 << 20];
    static const int sizes[] = {8 << 20, 20 << 20};
    for (int i = 0; i < 2; ++i) {
        struct drm_virtgpu_execbuffer args = {.size = sizes[i], .command = (uintptr_t)large,
            .bo_handles = (uintptr_t)&vertices.bo, .num_bo_handles = 1, .fence_fd = -1};
        call(DRM_IOCTL_VIRTGPU_EXECBUFFER, &args, "send a large command");
        finish(vertices);
    }
    memset(pixels, 0, W * H * 4);
    read_back(screen);
    check("After large commands", pixels, W, 1);
    qsort(trip, trips, sizeof(*trip), compare);
    printf("probe: gpu empty round trip %.3f ms, slowest 5%% %.3f ms\n",
           trip[trips / 2], trip[trips * 95 / 100]);

    for (int frame = quick ? -2 : -10; frame < frames; ++frame) {
        double start = now();
        busy_screen(frame);
        submit(both, 2);
        double sent = now();
        finish(screen);
        if (frame >= 0) {
            sending[frame] = sent - start;
            wall[frame] = now() - start;
        }
    }
    qsort(wall, frames, sizeof(*wall), compare);
    qsort(sending, frames, sizeof(*sending), compare);
    printf("probe: gpu frame %.1f ms, slowest 5%% %.1f ms, %.1f ms of it sending\n",
           wall[frames / 2], wall[frames * 95 / 100], sending[frames / 2]);

    double start = now();
    for (int i = 0; i < copies; ++i) read_back(screen);
    printf("probe: gpu copy back %.1f ms\n", (now() - start) / copies);
    close(gpu);
    return 0;
}
