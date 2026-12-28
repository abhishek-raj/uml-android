/* Checks whether virglrenderer can draw on this phone's GPU: gpu LIBRARY.
 * The commands are what a guest's Mesa virgl driver would send. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include "virglrenderer.h"

struct virgl_box { uint32_t x, y, z, w, h, d; };

/* From virglrenderer's virgl_protocol.h, virgl_hw.h and p_defines.h. */
enum { CREATE = 1, BIND = 2, VIEWPORT = 4, FRAMEBUFFER = 5, VERTEX_BUFFERS = 6, CLEAR = 7,
       DRAW = 8, INLINE_WRITE = 9, BIND_SHADER = 31, LINK_SHADER = 52 };
enum { BLEND = 1, RASTERIZER = 2, DSA = 3, SHADER = 4, VERTEX_ELEMENTS = 5, SURFACE = 8 };
enum { BGRA = 1, FLOAT4 = 31, R8 = 64, RGBA = 67 };
enum { TARGET_BUFFER = 0, TARGET_2D = 2, STRIP = 5 };

enum { W = 1080, H = 2340, SMALL = 300, LAYERS = 6, FRAMES = 120 };
enum { CTX = 1, SCREEN_RES = 1, VERTEX_RES = 2, BUFFER_RES = 3, DISPLAY_RES = 4 };

struct vertex { float position[4], color[4]; };

static __typeof__(virgl_renderer_init) *init;
static __typeof__(virgl_renderer_poll) *poll_fences;
static __typeof__(virgl_renderer_context_create) *context_create;
static __typeof__(virgl_renderer_resource_create) *resource_create;
static __typeof__(virgl_renderer_resource_import_eglimage) *import_image;
static __typeof__(virgl_renderer_ctx_attach_resource) *attach;
static __typeof__(virgl_renderer_submit_cmd) *submit_cmd;
static __typeof__(virgl_renderer_create_fence) *create_fence;
static __typeof__(virgl_renderer_transfer_read_iov) *read_iov;
static __typeof__(virgl_set_log_callback) *set_log;

static uint32_t cmd[65536], used, objects, fences;
static volatile uint32_t signalled;
static int renderer_errors;

static __attribute__((noreturn, format(printf, 1, 2))) void fail(const char *format, ...) {
    va_list args;
    va_start(args, format);
    printf("FAIL: ");
    vprintf(format, args);
    printf("\n");
    exit(1);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void on_fence(void *cookie, uint32_t fence) {
    (void)cookie;
    signalled = fence;
}

static void on_log(enum virgl_log_level_flags level, const char *message, void *data) {
    (void)data;
    if (level < VIRGL_LOG_LEVEL_ERROR) return;
    renderer_errors++;
    printf("virgl: %s%s", message, strchr(message, '\n') ? "" : "\n");
}

static void put(uint32_t value) {
    if (used == sizeof(cmd) / sizeof(*cmd)) fail("command buffer is full");
    cmd[used++] = value;
}

static void putf(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    put(bits);
}

static void begin(uint32_t command, uint32_t object, uint32_t length) {
    put(command | object << 8 | length << 16);
}

/* Appends bytes, zero-padded to whole words. */
static void block(const void *data, uint32_t bytes) {
    uint32_t words = (bytes + 3) / 4;
    if (used + words > sizeof(cmd) / sizeof(*cmd)) fail("command buffer is full");
    memset(cmd + used, 0, words * 4);
    memcpy(cmd + used, data, bytes);
    used += words;
}

static void submit(void) {
    int error = submit_cmd(cmd, CTX, used);
    used = 0;
    if (error) fail("commands were rejected (%d)", error);
}

static void finish(void) {
    uint32_t fence = ++fences;
    double limit = now() + 5000;
    int error = create_fence(fence, CTX);
    if (error) fail("fence was rejected (%d)", error);
    for (;;) {
        poll_fences();
        if (signalled >= fence) return;
        if (now() > limit) fail("the GPU did not finish within 5 seconds");
        usleep(50);
    }
}

static void bind_new(uint32_t object) {
    begin(BIND, object, 1);
    put(objects);
}

static void shader(uint32_t stage, const char *text) {
    uint32_t bytes = strlen(text) + 1;
    begin(CREATE, SHADER, 5 + (bytes + 3) / 4);
    put(++objects);
    put(stage);
    put(bytes);
    put(300);
    put(0);
    block(text, bytes);
    begin(BIND_SHADER, 0, 2);
    put(objects);
    put(stage);
}

static void surface(uint32_t resource, uint32_t format) {
    begin(CREATE, SURFACE, 5);
    put(++objects);
    put(resource);
    put(format);
    put(0);
    put(0);
    begin(FRAMEBUFFER, 0, 3);
    put(1);
    put(0);
    put(objects);
}

static void clear(float r, float g, float b) {
    begin(CLEAR, 0, 8);
    put(1 << 2);
    putf(r);
    putf(g);
    putf(b);
    putf(1);
    put(0);
    put(0);
    put(0);
}

static void draw(uint32_t start) {
    begin(DRAW, 0, 12);
    put(start);
    put(4);
    put(STRIP);
    put(0);
    put(1);
    for (int i = 0; i < 5; ++i) put(0);
    put(~0u);
    put(0);
}

static void vertex_buffer(uint32_t offset) {
    begin(VERTEX_BUFFERS, 0, 3);
    put(sizeof(struct vertex));
    put(offset);
    put(VERTEX_RES);
}

static void write_vertices(const struct vertex *data, uint32_t bytes) {
    begin(INLINE_WRITE, 0, 11 + bytes / 4);
    put(VERTEX_RES);
    for (int i = 0; i < 7; ++i) put(0);
    put(bytes);
    put(1);
    put(1);
    block(data, bytes);
}

static void quad(struct vertex *v, float x0, float y0, float x1, float y1,
                 float r, float g, float b, float a) {
    float x[] = {x0, x1, x0, x1}, y[] = {y0, y0, y1, y1};
    for (int i = 0; i < 4; ++i)
        v[i] = (struct vertex){{x[i], y[i], 0, 1}, {r, g, b, a}};
}

static void state(void) {
    begin(CREATE, VERTEX_ELEMENTS, 9);
    put(++objects);
    for (int i = 0; i < 2; ++i) {
        put(i * 16);
        put(0);
        put(0);
        put(FLOAT4);
    }
    bind_new(VERTEX_ELEMENTS);
    uint32_t vertex = objects + 1;
    shader(0, "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], COLOR\n"
              "  0: MOV OUT[1], IN[1]\n  1: MOV OUT[0], IN[0]\n  2: END\n");
    shader(1, "FRAG\nDCL IN[0], COLOR, LINEAR\nDCL OUT[0], COLOR\n"
              "  0: MOV OUT[0], IN[0]\n  1: END\n");
    begin(LINK_SHADER, 0, 6);
    put(vertex);
    put(vertex + 1);
    for (int i = 0; i < 4; ++i) put(0);
    begin(CREATE, BLEND, 11);
    put(++objects);
    put(0);
    put(0);
    /* Normal alpha blending on all channels. */
    uint32_t alpha = 1 | 3 << 4 | 0x13 << 9 | 1 << 17 | 0x13 << 22 | 0xfu << 27;
    for (int i = 0; i < 8; ++i) put(i ? 0 : alpha);
    bind_new(BLEND);
    begin(CREATE, DSA, 5);
    put(++objects);
    for (int i = 0; i < 4; ++i) put(0);
    bind_new(DSA);
    begin(CREATE, RASTERIZER, 9);
    put(++objects);
    put(1 << 1 | 1 << 29 | 1 << 30);
    putf(1);
    put(0);
    put(0);
    putf(1);
    for (int i = 0; i < 3; ++i) put(0);
    bind_new(RASTERIZER);
    begin(VIEWPORT, 0, 7);
    put(0);
    for (int i = 0; i < 2; ++i) {
        putf(W / 2.0f);
        putf(H / 2.0f);
        putf(0.5f);
    }
}

static void resource(uint32_t handle, uint32_t target, uint32_t format, uint32_t bind,
                     uint32_t width, uint32_t height, EGLImageKHR image) {
    struct virgl_renderer_resource_create_args args = {.handle = handle, .target = target,
        .format = format, .bind = bind, .width = width, .height = height, .depth = 1,
        .array_size = 1};
    int error = image ? import_image(&args, image) : resource_create(&args, NULL, 0);
    if (error) fail("%s was rejected (%d)", image ? "Android screen buffer" : "resource", error);
    attach(CTX, handle);
}

/* Compares each channel, allowing for rounding. */
static void expect(const char *what, uint32_t got, uint32_t want) {
    for (int shift = 0; shift < 32; shift += 8)
        if (abs((int)(got >> shift & 255) - (int)(want >> shift & 255)) > 2)
            fail("%s: pixel is %08x instead of %08x", what, got, want);
}

/* Blue screen, a red square in the middle and half-transparent green over its right half. */
static void picture(void) {
    struct vertex v[8];
    quad(v, -.5f, -.5f, .5f, .5f, 1, 0, 0, 1);
    quad(v + 4, 0, -.5f, .5f, .5f, 0, 1, 0, .5f);
    write_vertices(v, sizeof(v));
    clear(0, 0, 1);
    vertex_buffer(0);
    draw(0);
    draw(4);
    submit();
    finish();
}

static void check(const char *what, const uint32_t *pixels, uint32_t stride, int bgra) {
    uint32_t red = bgra ? 0xffff0000 : 0xff0000ff, blue = bgra ? 0xff0000ff : 0xffff0000;
    uint32_t mixed = bgra ? 0xff808000 : 0xff008080;
    expect(what, pixels[(size_t)stride * 20 + 20], blue);
    expect(what, pixels[(size_t)stride * (H / 2) + W * 3 / 8], red);
    expect(what, pixels[(size_t)stride * (H / 2) + W * 5 / 8], mixed);
}

static int compare(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* A busy app screen: full-screen layers, then many small items drawn one by one. */
static void benchmark(const char *what) {
    static struct vertex v[(LAYERS + SMALL) * 4];
    static double wall[FRAMES], cpu[FRAMES];
    for (int frame = -10; frame < FRAMES; ++frame) {
        double start = now();
        for (int i = 0; i < LAYERS; ++i)
            quad(v + i * 4, -1, -1, 1, 1, i / 6.0f, .5f, 1 - i / 6.0f, .4f);
        for (int i = 0; i < SMALL; ++i) {
            float x = -1 + (i % 15) / 7.5f, y = -1 + (i / 15 + (frame & 15) / 16.0f) / 10.0f;
            quad(v + (LAYERS + i) * 4, x, y, x + .12f, y + .08f, 1, i / 300.0f, 0, .8f);
        }
        write_vertices(v, sizeof(v));
        clear(0, 0, 0);
        for (int i = 0; i < LAYERS + SMALL; ++i) {
            vertex_buffer(i * 4 * sizeof(struct vertex));
            draw(0);
        }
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
    resource(handle, TARGET_2D, RGBA, VIRGL_RES_BIND_RENDER_TARGET |
             VIRGL_RES_BIND_SAMPLER_VIEW, W, H, image);
    surface(handle, RGBA);
    return buffer;
}

static void *load(void *library, const char *name) {
    void *symbol = dlsym(library, name);
    if (!symbol) fail("%s", dlerror());
    return symbol;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2) return 2;
    /* Termux's build picks its Android mode from the program name when loaded. */
    setprogname("virgl_test_server_android");
    void *library = dlopen(argv[1], RTLD_NOW);
    if (!library) fail("%s", dlerror());
    init = load(library, "virgl_renderer_init");
    poll_fences = load(library, "virgl_renderer_poll");
    context_create = load(library, "virgl_renderer_context_create");
    resource_create = load(library, "virgl_renderer_resource_create");
    import_image = load(library, "virgl_renderer_resource_import_eglimage");
    attach = load(library, "virgl_renderer_ctx_attach_resource");
    submit_cmd = load(library, "virgl_renderer_submit_cmd");
    create_fence = load(library, "virgl_renderer_create_fence");
    read_iov = load(library, "virgl_renderer_transfer_read_iov");
    set_log = load(library, "virgl_set_log_callback");
    void (*paths)(const char *, const char *, const char *, const char *);
    *(void **)&paths = load(library, "epoxy_set_library_paths");
    paths("libEGL.so", "libGLESv1_CM.so", "libGLESv2.so", "libGLESv2.so");
    set_log(on_log, NULL, NULL);

    struct virgl_renderer_callbacks callbacks = {.version = 1, .write_fence = on_fence};
    int error = init(&callbacks, VIRGL_RENDERER_USE_EGL | VIRGL_RENDERER_USE_SURFACELESS |
                     VIRGL_RENDERER_USE_GLES, &callbacks);
    if (error) fail("VirGL did not start (%d)", error);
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
    if ((error = context_create(CTX, 5, "check"))) fail("no VirGL context (%d)", error);

    resource(SCREEN_RES, TARGET_2D, BGRA, VIRGL_RES_BIND_RENDER_TARGET |
             VIRGL_RES_BIND_SAMPLER_VIEW, W, H, NULL);
    resource(VERTEX_RES, TARGET_BUFFER, R8, VIRGL_RES_BIND_VERTEX_BUFFER,
             (LAYERS + SMALL) * 4 * sizeof(struct vertex), 1, NULL);
    surface(SCREEN_RES, BGRA);
    state();
    picture();
    uint32_t *pixels = malloc(W * H * 4);
    if (!pixels) fail("out of memory");
    struct virgl_box box = {.w = W, .h = H, .d = 1};
    struct iovec iov = {pixels, W * H * 4};
    error = read_iov(SCREEN_RES, CTX, 0, W * 4, 0, &box, 0, &iov, 1);
    if (error) fail("cannot read the picture back (%d)", error);
    check("Drawing", pixels, W, 1);
    printf("Drawing: correct\n");
    benchmark("Drawing speed");
    double start = now();
    for (int i = 0; i < 20; ++i)
        if (read_iov(SCREEN_RES, CTX, 0, W * 4, 0, &box, 0, &iov, 1)) fail("cannot read back");
    printf("Copying a frame back to the CPU: %.1f ms\n", (now() - start) / 20);

    AHardwareBuffer *buffer = screen_buffer(BUFFER_RES, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN);
    picture();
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
    if (renderer_errors) fail("VirGL reported %d errors", renderer_errors);
    printf("PASS\n");
    return 0;
}
