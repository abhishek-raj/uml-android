/* Loads Termux's virglrenderer and starts it on the phone's own OpenGL ES driver. */
#pragma once
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include "virglrenderer.h"

struct virgl_box { uint32_t x, y, z, w, h, d; };

#define VIRGL_FUNCTIONS(X) \
    X(init) X(poll) X(get_poll_fd) X(context_create) X(context_destroy) X(resource_create) \
    X(resource_import_eglimage) X(resource_unref) X(resource_attach_iov) X(resource_detach_iov) \
    X(ctx_attach_resource) X(ctx_detach_resource) X(submit_cmd) X(create_fence) \
    X(transfer_read_iov) X(transfer_write_iov) X(get_cap_set) X(fill_caps)

static struct {
#define X(name) __typeof__(virgl_renderer_##name) *name;
    VIRGL_FUNCTIONS(X)
#undef X
} virgl;

static int virgl_errors;

static void virgl_log(enum virgl_log_level_flags level, const char *message, void *data) {
    (void)data;
    if (level < VIRGL_LOG_LEVEL_ERROR) return;
    virgl_errors++;
    printf("virgl: %s%s", message, strchr(message, '\n') ? "" : "\n");
}

static void *virgl_symbol(void *library, const char *name) {
    void *symbol = dlsym(library, name);
    if (!symbol) {
        printf("FAIL: %s\n", dlerror());
        exit(1);
    }
    return symbol;
}

static void virgl_start(const char *path, int flags, void (*on_fence)(void *, uint32_t)) {
    /* Termux's build picks its Android mode from the program name when loaded. */
    setprogname("virgl_test_server_android");
    void *library = dlopen(path, RTLD_NOW);
    if (!library) {
        printf("FAIL: %s\n", dlerror());
        exit(1);
    }
#define X(name) virgl.name = virgl_symbol(library, "virgl_renderer_" #name);
    VIRGL_FUNCTIONS(X)
#undef X
    __typeof__(virgl_set_log_callback) *set_log = virgl_symbol(library, "virgl_set_log_callback");
    void (*paths)(const char *, const char *, const char *, const char *);
    *(void **)&paths = virgl_symbol(library, "epoxy_set_library_paths");
    paths("libEGL.so", "libGLESv1_CM.so", "libGLESv2.so", "libGLESv2.so");
    set_log(virgl_log, NULL, NULL);
    static struct virgl_renderer_callbacks callbacks = {.version = 1};
    callbacks.write_fence = on_fence;
    int error = virgl.init(&callbacks, flags | VIRGL_RENDERER_USE_EGL |
                           VIRGL_RENDERER_USE_SURFACELESS | VIRGL_RENDERER_USE_GLES, &callbacks);
    if (error) {
        printf("FAIL: VirGL did not start (%d)\n", error);
        exit(1);
    }
}
