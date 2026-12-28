/* Checks whether virglrenderer can draw on this phone's GPU: gpu LIBRARY.
 * The commands are what a guest's Mesa virgl driver would send. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/hardware_buffer.h>
#include <time.h>
#include <unistd.h>
#include "../android/virgl.h"
#include "../android/virgl_scene.h"

enum { FRAMES = 120 };
enum { CTX = 1, SCREEN_RES = 1, VERTEX_RES = 2, BUFFER_RES = 3, DISPLAY_RES = 4 };

static uint32_t fences;
static volatile uint32_t signalled;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void on_fence(void *cookie, uint32_t fence) {
    (void)cookie;
    signalled = fence;
}

static void submit(void) {
    int error = virgl.submit_cmd(cmd, CTX, used);
    used = 0;
    if (error) fail("commands were rejected (%d)", error);
}

static void finish(void) {
    uint32_t fence = ++fences;
    double limit = now() + 5000;
    int error = virgl.create_fence(fence, CTX);
    if (error) fail("fence was rejected (%d)", error);
    for (;;) {
        virgl.poll();
        if (signalled >= fence) return;
        if (now() > limit) fail("the GPU did not finish within 5 seconds");
        usleep(50);
    }
}

static void resource(uint32_t handle, uint32_t target, uint32_t format, uint32_t bind,
                     uint32_t width, uint32_t height, EGLImageKHR image) {
    struct virgl_renderer_resource_create_args args = {.handle = handle, .target = target,
        .format = format, .bind = bind, .width = width, .height = height, .depth = 1,
        .array_size = 1};
    int error = image ? virgl.resource_import_eglimage(&args, image)
                      : virgl.resource_create(&args, NULL, 0);
    if (error) fail("%s was rejected (%d)", image ? "Android screen buffer" : "resource", error);
    virgl.ctx_attach_resource(CTX, handle);
}

static void benchmark(const char *what) {
    static double wall[FRAMES], cpu[FRAMES];
    for (int frame = -10; frame < FRAMES; ++frame) {
        double start = now();
        busy_screen(frame);
        submit();
        double sent = now();
        finish();
        if (frame >= 0) {
            cpu[frame] = sent - start;
            wall[frame] = now() - start;
        }
    }
    qsort(wall, FRAMES, sizeof(*wall), compare);
    qsort(cpu, FRAMES, sizeof(*cpu), compare);
    printf("%s: %.1f ms a frame (slowest 5%%: %.1f ms), %.1f ms of it sending commands\n",
           what, wall[FRAMES / 2], wall[FRAMES * 95 / 100], cpu[FRAMES / 2]);
}

/* Makes an Android screen buffer the drawing target. */
static AHardwareBuffer *screen_buffer(uint32_t handle, uint64_t usage) {
    AHardwareBuffer *buffer;
    AHardwareBuffer_Desc desc = {.width = W, .height = H, .layers = 1,
        .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = usage | AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER |
                 AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE};
    int error = AHardwareBuffer_allocate(&desc, &buffer);
    if (error) fail("no screen buffer (%d)", error);
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)
        eglGetProcAddress("eglGetNativeClientBufferANDROID");
    PFNEGLCREATEIMAGEKHRPROC create = (PFNEGLCREATEIMAGEKHRPROC)
        eglGetProcAddress("eglCreateImageKHR");
    if (!client || !create) fail("no screen buffer support in EGL");
    EGLint preserve[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR image = create(eglGetCurrentDisplay(), EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                               client(buffer), preserve);
    if (!image) fail("cannot use a screen buffer in EGL (%x)", eglGetError());
    resource(handle, TARGET_2D, RGBA, BIND_TARGET |
             BIND_SAMPLER, W, H, image);
    surface(handle, RGBA);
    return buffer;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2) return 2;
    virgl_start(argv[1], 0, on_fence);
    vertex_resource = VERTEX_RES;
    int error;
    const char *name = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    if (!name || !version) fail("no OpenGL context");
    printf("GPU: %s, %s\n", name, version);
    if (strcasestr(name, "swiftshader") || strcasestr(name, "llvmpipe"))
        fail("this is a software renderer");
    EGLDisplay display = eglGetCurrentDisplay();
    const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
    printf("GPU fences for the screen: %s\n",
           extensions && strstr(extensions, "EGL_ANDROID_native_fence_sync") ? "yes" : "no");
    if ((error = virgl.context_create(CTX, 5, "check"))) fail("no VirGL context (%d)", error);

    resource(SCREEN_RES, TARGET_2D, BGRA, BIND_TARGET |
             BIND_SAMPLER, W, H, NULL);
    resource(VERTEX_RES, TARGET_BUFFER, R8, BIND_VERTEX,
             VERTEX_BYTES, 1, NULL);
    surface(SCREEN_RES, BGRA);
    state();
    picture();
    submit();
    finish();
    uint32_t *pixels = malloc(W * H * 4);
    if (!pixels) fail("out of memory");
    struct virgl_box box = {.w = W, .h = H, .d = 1};
    struct iovec iov = {pixels, W * H * 4};
    error = virgl.transfer_read_iov(SCREEN_RES, CTX, 0, W * 4, 0, &box, 0, &iov, 1);
    if (error) fail("cannot read the picture back (%d)", error);
    check("Drawing", pixels, W, 1);
    printf("Drawing: correct\n");
    benchmark("Drawing speed");
    double start = now();
    for (int i = 0; i < 20; ++i)
        if (virgl.transfer_read_iov(SCREEN_RES, CTX, 0, W * 4, 0, &box, 0, &iov, 1))
            fail("cannot read back");
    printf("Copying a frame back to the CPU: %.1f ms\n", (now() - start) / 20);

    AHardwareBuffer *buffer = screen_buffer(BUFFER_RES, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN);
    picture();
    submit();
    finish();
    AHardwareBuffer_Desc desc;
    void *mapped;
    AHardwareBuffer_describe(buffer, &desc);
    if ((error = AHardwareBuffer_lock(buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, NULL,
                                      &mapped))) fail("cannot read the screen buffer (%d)", error);
    check("Direct drawing", mapped, desc.stride, 0);
    AHardwareBuffer_unlock(buffer, NULL);
    printf("Drawing directly into an Android screen buffer: correct\n");
    /* CPU access can force a slower layout, so time a buffer meant only for the screen. */
    screen_buffer(DISPLAY_RES, AHARDWAREBUFFER_USAGE_COMPOSER_OVERLAY);
    benchmark("Direct drawing speed");
    if (virgl_errors) fail("VirGL reported %d errors", virgl_errors);
    printf("PASS\n");
    return 0;
}
