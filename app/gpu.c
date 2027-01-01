/* Checks whether virglrenderer can draw on this phone's GPU: gpu LIBRARY.
 * The commands are what a guest's Mesa virgl driver would send. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/hardware_buffer.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <signal.h>
#include "../android/scanout.h"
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

static void check_scanout(const char *library) {
    virgl_start(library, VIRGL_RENDERER_THREAD_SYNC, on_fence);
    if (virgl.context_create(CTX, 5, "check")) fail("No scanout context");
    vertex_resource = VERTEX_RES;
    resource(SCREEN_RES, TARGET_2D, BGRA, BIND_TARGET | BIND_SAMPLER, W, H, NULL);
    resource(VERTEX_RES, TARGET_BUFFER, R8, BIND_VERTEX, VERTEX_BYTES, 1, NULL);
    surface(SCREEN_RES, BGRA);
    state();
    picture();
    submit();
    finish();
    int pair[2];
    AHardwareBuffer *slot = allocate_slot(W, H), *peer = NULL;
    if (!slot || socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) ||
        AHardwareBuffer_sendHandleToUnixSocket(slot, pair[0]) ||
        AHardwareBuffer_recvHandleFromUnixSocket(pair[1], &peer))
        fail("Cannot share a scanout buffer");
    close(pair[0]);
    close(pair[1]);
    virgl.force_ctx_0();
    struct virgl_renderer_resource_info info;
    GLuint target = import_slot(peer);
    if (!target || virgl.resource_get_info(SCREEN_RES, &info) ||
        !copy_texture(info.tex_id, target, 0, 0, W, H, false))
        fail("Cannot blit a scanout texture");
    /* Exercise the consumer in an independent EGL context, without shared GL names. */
    EGLDisplay display = eglGetCurrentDisplay();
    EGLContext producer = eglGetCurrentContext();
    EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint size[] = {EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE};
    EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(display, attrs, &config, 1, &count) || !count) fail("No EGL config");
    EGLSurface window = eglCreatePbufferSurface(display, config, size);
    EGLContext consumer = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (!window || !consumer || !eglMakeCurrent(display, window, window, consumer))
        fail("Cannot start scanout consumer");
    GLuint source = import_slot(slot);
    if (!source) fail("Cannot import scanout on consumer");
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
    glBlitFramebuffer(0, 0, W, H, 0, H, W, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    uint32_t sample;
    glReadPixels(W * 3 / 8, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &sample);
    expect("Scanout consumer", sample, 0xff0000ff);
    if (glGetError() != GL_NO_ERROR ||
        !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, producer))
        fail("Cannot return to scanout producer");
    eglDestroyContext(display, consumer);
    eglDestroySurface(display, window);
    AHardwareBuffer_Desc desc;
    AHardwareBuffer_describe(slot, &desc);
    void *pixels;
    if (AHardwareBuffer_lock(slot, AHARDWAREBUFFER_USAGE_CPU_READ_RARELY, -1, NULL, &pixels))
        fail("Cannot check shared scanout pixels");
    check("Shared GPU scanout", pixels, desc.stride, 0);
    AHardwareBuffer_unlock(slot, NULL);
    double start = now();
    for (int i = 0; i < 20; ++i)
        if (!copy_texture(info.tex_id, target, 0, 0, W, H, false)) fail("Shared scanout failed");
    printf("Shared GPU scanout: correct, %.1f ms per blit\n", (now() - start) / 20);
    glDeleteFramebuffers(1, &target);
    AHardwareBuffer_release(peer);
    AHardwareBuffer_release(slot);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2) return 2;
    /* Optional scanout support must not decide whether regular VirGL works. */
    pid_t child = fork();
    if (!child) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        alarm(15);
        check_scanout(argv[1]);
        _exit(0);
    }
    int status;
    if (child < 0 || waitpid(child, &status, 0) != child || status != 0)
        printf("Shared GPU buffers unavailable; checking regular GPU mode\n");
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
