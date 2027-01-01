/* Process and memory primitives that Java cannot do by itself. */
#define _GNU_SOURCE
#include <android/native_window_jni.h>
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/system_properties.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../android/uml_mailbox.h"
#include "../android/scanout.h"

#define JAVA(type, name) JNIEXPORT type JNICALL Java_dev_rajab_umlapp_Native_##name

static void fail(JNIEnv *env, const char *what) {
    char text[160];
    snprintf(text, sizeof(text), "%s: %s", what, strerror(errno));
    (*env)->ThrowNew(env, (*env)->FindClass(env, "java/io/IOException"), text);
}

static char **strings(JNIEnv *env, jobjectArray array) {
    jsize n = (*env)->GetArrayLength(env, array);
    char **out = calloc(n + 1, sizeof(*out));
    for (jsize i = 0; out && i < n; ++i) {
        jstring s = (*env)->GetObjectArrayElement(env, array, i);
        const char *c = (*env)->GetStringUTFChars(env, s, NULL);
        out[i] = strdup(c);
        (*env)->ReleaseStringUTFChars(env, s, c);
        (*env)->DeleteLocalRef(env, s);
    }
    return out;
}

static void release(char **array) {
    for (char **p = array; p && *p; ++p) free(*p);
    free(array);
}

JAVA(jint, memfd)(JNIEnv *env, jclass c, jstring name, jlong size) {
    (void)c;
    const char *n = (*env)->GetStringUTFChars(env, name, NULL);
    int fd = syscall(SYS_memfd_create, n, MFD_CLOEXEC);
    (*env)->ReleaseStringUTFChars(env, name, n);
    if (fd >= 0 && ftruncate(fd, size)) {
        close(fd);
        fd = -1;
    }
    if (fd < 0) fail(env, "memfd");
    return fd;
}

/* Starts argv[0] in its own session with only stdin, output and the kept fds. */
JAVA(jint, spawn)(JNIEnv *env, jclass c, jobjectArray jargv, jobjectArray jenv,
                  jstring jdir, jint output, jintArray jkeep) {
    (void)c;
    char **argv = strings(env, jargv), **envp = strings(env, jenv);
    const char *dir = (*env)->GetStringUTFChars(env, jdir, NULL);
    jsize kept = (*env)->GetArrayLength(env, jkeep);
    jint *keep = (*env)->GetIntArrayElements(env, jkeep, NULL);
    int status[2], error = 0;
    pid_t pid = -1;
    if (argv && envp && !pipe2(status, O_CLOEXEC)) {
        pid = fork();
        if (!pid) {
            /* Only async-signal-safe calls here: other ART threads held locks. */
            sigset_t none;
            sigemptyset(&none);
            for (int sig = 1; sig < 32; ++sig) signal(sig, SIG_DFL);
            sigprocmask(SIG_SETMASK, &none, NULL);
            setsid();
            int null = open("/dev/null", O_RDWR);
            if (null >= 0 && dup2(null, 0) == 0 && dup2(output, 1) == 1 && dup2(output, 2) == 2 &&
                !chdir(dir)) {
                for (jsize i = 0; i < kept; ++i) fcntl(keep[i], F_SETFD, 0);
                execve(argv[0], argv, envp);
            }
            error = errno;
            write(status[1], &error, sizeof(error));
            _exit(127);
        }
        if (pid < 0) error = errno;
        close(status[1]);
        if (pid > 0 && read(status[0], &error, sizeof(error)) == sizeof(error)) {
            waitpid(pid, NULL, 0);
            pid = -1;
        }
        close(status[0]);
    } else {
        error = errno;
    }
    (*env)->ReleaseIntArrayElements(env, jkeep, keep, JNI_ABORT);
    (*env)->ReleaseStringUTFChars(env, jdir, dir);
    release(argv);
    release(envp);
    if (pid < 0) {
        errno = error;
        fail(env, "Cannot start process");
    }
    return pid;
}

/* Empty if the property is not set or not readable. */
JAVA(jstring, property)(JNIEnv *env, jclass c, jstring name) {
    (void)c;
    char value[PROP_VALUE_MAX] = "";
    const char *n = (*env)->GetStringUTFChars(env, name, NULL);
    __system_property_get(n, value);
    (*env)->ReleaseStringUTFChars(env, name, n);
    return (*env)->NewStringUTF(env, value);
}

/* Exit status, or 128 + signal. */
JAVA(jint, waitFor)(JNIEnv *env, jclass c, jint pid) {
    (void)env; (void)c;
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* False if the thread may currently run outside the mask, or is gone. */
JAVA(jboolean, within)(JNIEnv *env, jclass c, jint tid, jlong mask) {
    (void)env; (void)c;
    cpu_set_t set;
    if (sched_getaffinity(tid, sizeof(set), &set)) return JNI_FALSE;
    for (int cpu = 0; cpu < 64; ++cpu)
        if (CPU_ISSET(cpu, &set) && !(mask >> cpu & 1)) return JNI_FALSE;
    return JNI_TRUE;
}

JAVA(void, pin)(JNIEnv *env, jclass c, jint tid, jlong mask) {
    (void)env; (void)c;
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int cpu = 0; cpu < 64; ++cpu)
        if (mask >> cpu & 1) CPU_SET(cpu, &set);
    sched_setaffinity(tid, sizeof(set), &set);
}

/* A pipe for sound: 16 KiB holds 93 ms, which bounds the delay. */
JAVA(jintArray, soundPipe)(JNIEnv *env, jclass c) {
    (void)c;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC)) {
        fail(env, "sound pipe");
        return NULL;
    }
    fcntl(fds[1], F_SETPIPE_SZ, 16384);
    jintArray out = (*env)->NewIntArray(env, 2);
    (*env)->SetIntArrayRegion(env, out, 0, 2, fds);
    return out;
}

JAVA(jintArray, pair)(JNIEnv *env, jclass c) {
    (void)c;
    int fds[2], size = 1 << 20;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds)) {
        fail(env, "socketpair");
        return NULL;
    }
    for (int i = 0; i < 2; ++i) {
        setsockopt(fds[i], SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
        setsockopt(fds[i], SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    }
    jintArray out = (*env)->NewIntArray(env, 2);
    (*env)->SetIntArrayRegion(env, out, 0, 2, fds);
    return out;
}

JAVA(void, close)(JNIEnv *env, jclass c, jint fd) {
    (void)env; (void)c;
    close(fd);
}

/* UML's management socket: linux/arch/um/drivers/mconsole.h, version 2. */
JAVA(jstring, mconsole)(JNIEnv *env, jclass c, jstring jpath, jstring jcommand) {
    (void)c;
    struct { uint32_t magic, version, length; char data[512]; } request = {0xcafebabe, 2, 0, {0}};
    struct { uint32_t error, more, length; char data[512]; } reply;
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    struct sockaddr_un self = {.sun_family = AF_UNIX};
    struct timeval limit = {.tv_sec = 10};
    static char text[65536];
    size_t used = 0;
    const char *path = (*env)->GetStringUTFChars(env, jpath, NULL);
    const char *command = (*env)->GetStringUTFChars(env, jcommand, NULL);
    request.length = strlen(command);
    int bad = strlen(path) >= sizeof(address.sun_path) || request.length > sizeof(request.data);
    if (!bad) {
        strcpy(address.sun_path, path);
        memcpy(request.data, command, request.length);
    }
    (*env)->ReleaseStringUTFChars(env, jpath, path);
    (*env)->ReleaseStringUTFChars(env, jcommand, command);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (bad) errno = EINVAL;
    /* An address of only the family makes the kernel pick an abstract name. */
    if (bad || fd < 0 || setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) ||
        bind(fd, (struct sockaddr *)&self, sizeof(self.sun_family)) ||
        connect(fd, (struct sockaddr *)&address, sizeof(address)) ||
        send(fd, &request, sizeof(request), 0) != sizeof(request))
        goto failed;
    do {
        ssize_t n = recv(fd, &reply, sizeof(reply), 0);
        if (n < (ssize_t)offsetof(typeof(reply), data)) goto failed;
        size_t length = reply.length < sizeof(reply.data) ? reply.length : sizeof(reply.data);
        length = strnlen(reply.data, length);
        if (used + length < sizeof(text)) {
            memcpy(text + used, reply.data, length);
            used += length;
        }
    } while (reply.more);
    close(fd);
    text[used] = 0;
    if (reply.error) {
        (*env)->ThrowNew(env, (*env)->FindClass(env, "java/io/IOException"), text);
        return NULL;
    }
    return (*env)->NewStringUTF(env, text);
failed:
    fail(env, "UML console");
    if (fd >= 0) close(fd);
    return NULL;
}

/* The mailbox shared with the guest's /dev/uml-display driver. */

JAVA(void, input)(JNIEnv *env, jclass c, jlong frame, jint fd, jstring command) {
    (void)c;
    struct uml_mailbox *box = (void *)frame;
    unsigned head = __atomic_load_n(&box->head, __ATOMIC_RELAXED);
    unsigned used = head - __atomic_load_n(&box->tail, __ATOMIC_ACQUIRE);
    if (used >= UML_EVENTS) return;
    const char *text = (*env)->GetStringUTFChars(env, command, NULL);
    if (!text) return;
    char *slot = box->events[head % UML_EVENTS];
    // Reserve the final slot to release a finger even under sustained overload.
    if (used == UML_EVENTS - 1)
        strcpy(slot, "cancel");
    else
        strlcpy(slot, text, UML_EVENT_SIZE);
    (*env)->ReleaseStringUTFChars(env, command, text);
    __atomic_store_n(&box->head, head + 1, __ATOMIC_RELEASE);
    // Always kick: a consumer may have drained the queue during publication.
    ssize_t n;
    do {
        n = send(fd, "i", 1, MSG_DONTWAIT | MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    if (n < 0 && errno != EAGAIN) fail(env, "Input notification");
}

JAVA(jboolean, trimCache)(JNIEnv *env, jclass c, jint fd) {
    (void)env; (void)c;
    return send(fd, "r", 1, MSG_DONTWAIT | MSG_NOSIGNAL) == 1;
}

JAVA(jint, frameSignal)(JNIEnv *env, jclass c) {
    (void)c;
    int fd = eventfd(0, EFD_CLOEXEC);
    if (fd < 0) fail(env, "Frame eventfd");
    return fd;
}

JAVA(void, wake)(JNIEnv *env, jclass c, jint fd) {
    (void)env; (void)c;
    while (eventfd_write(fd, 1) < 0 && errno == EINTR) {}
}

JAVA(void, awaitFrame)(JNIEnv *env, jclass c, jint fd) {
    (void)c;
    eventfd_t count;
    while (eventfd_read(fd, &count) < 0) {
        if (errno == EINTR) continue;
        fail(env, "Frame notification");
        return;
    }
}

JAVA(jlong, map)(JNIEnv *env, jclass c, jint fd, jint width, jint height) {
    (void)c;
    if (!UML_SIZE_VALID(width, height)) {
        errno = EINVAL;
        fail(env, "display size");
        return 0;
    }
    struct uml_mailbox *p = mmap(NULL, UML_HEADER + 12 * width * height,
                                 PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        fail(env, "mmap");
        return 0;
    }
    p->front = UML_FRONT;
    p->width = width;
    p->height = height;
    return (jlong)p;
}

JAVA(void, unmap)(JNIEnv *env, jclass c, jlong frame, jint bytes) {
    (void)env; (void)c;
    munmap((void *)frame, bytes);
}

struct slots {
    AHardwareBuffer *buffer[3];
    int width, height;
};

JAVA(void, releaseBuffers)(JNIEnv *env, jclass c, jlong handle) {
    (void)env; (void)c;
    struct slots *slots = (void *)handle;
    for (int i = 0; i < 3; i++)
        if (slots->buffer[i]) AHardwareBuffer_release(slots->buffer[i]);
    free(slots);
}

JAVA(jlong, shareBuffers)(JNIEnv *env, jclass c, jint channel, jint width, jint height) {
    struct slots *slots = calloc(1, sizeof(*slots));
    if (!slots) return 0;
    slots->width = width;
    slots->height = height;
    for (int i = 0; i < 3; i++) {
        slots->buffer[i] = allocate_slot(width, height);
        if (!slots->buffer[i] || AHardwareBuffer_sendHandleToUnixSocket(slots->buffer[i], channel)) {
            Java_dev_rajab_umlapp_Native_releaseBuffers(env, c, (jlong)slots);
            return 0;
        }
    }
    return (jlong)slots;
}

/* Keep the front slot until the next exchange, even across surface recreation. */
static int acquire_frame(struct uml_mailbox *box, bool again) {
    if (__atomic_load_n(&box->middle, __ATOMIC_ACQUIRE) & UML_DIRTY)
        box->front = __atomic_exchange_n(&box->middle, box->front & ~UML_DIRTY, __ATOMIC_ACQ_REL);
    else if (!again || !(box->front & UML_DIRTY))
        return -1;
    unsigned slot = box->front & ~UML_DIRTY;
    return slot < 3 ? (int)slot : -1;
}

struct display {
    EGLDisplay egl;
    EGLContext context;
    EGLSurface surface;
    GLuint fbo[3], upload;
    int width, height;
    bool shared_frame;
    GLsync reading;
};

/* The front slot belongs to us until the next exchange. Let the window swap
 * and the producer run while the GPU is still reading that slot. */
static void finish_read(struct display *d) {
    if (!d->reading) return;
    GLenum status = glClientWaitSync(d->reading, GL_SYNC_FLUSH_COMMANDS_BIT, 100000000);
    if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
        glFinish();
    glDeleteSync(d->reading);
    d->reading = NULL;
}

JAVA(void, closeDisplay)(JNIEnv *env, jclass c, jlong handle) {
    (void)env; (void)c;
    struct display *d = (void *)handle;
    if (d->egl) {
        finish_read(d);
        eglMakeCurrent(d->egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (d->surface) eglDestroySurface(d->egl, d->surface);
        if (d->context) eglDestroyContext(d->egl, d->context);
        eglTerminate(d->egl);
    }
    free(d);
}

JAVA(jlong, openDisplay)(JNIEnv *env, jclass c, jobject surface, jlong buffers, jboolean encoder) {
    struct slots *slots = (void *)buffers;
    struct display *d = calloc(1, sizeof(*d));
    if (!d) return 0;
    EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        encoder ? EGL_RECORDABLE_ANDROID : EGL_NONE, EGL_TRUE, EGL_NONE};
    EGLint context[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLConfig config;
    EGLint count;
    d->egl = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(d->egl, NULL, NULL) ||
        !eglChooseConfig(d->egl, attrs, &config, 1, &count) || !count) goto failed;
    d->context = eglCreateContext(d->egl, config, EGL_NO_CONTEXT, context);
    if (!d->context) goto failed;
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    if (!window) goto failed;
    d->surface = eglCreateWindowSurface(d->egl, config, window, NULL);
    ANativeWindow_release(window);
    if (!d->surface || !eglMakeCurrent(d->egl, d->surface, d->surface, d->context)) goto failed;
    for (int i = 0; i < 3; i++) {
        d->fbo[i] = import_slot(slots->buffer[i]);
        if (!d->fbo[i]) goto failed;
    }
    glGenTextures(1, &d->upload);
    glBindTexture(GL_TEXTURE_2D, d->upload);
    d->width = slots->width;
    d->height = slots->height;
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, d->width, d->height);
    return (jlong)d;
failed:
    Java_dev_rajab_umlapp_Native_closeDisplay(env, c, (jlong)d);
    return 0;
}

JAVA(jboolean, drawDisplay)(JNIEnv *env, jclass c, jlong handle, jlong frame, jboolean again) {
    (void)env; (void)c;
    struct display *d = (void *)handle;
    int w = d->width, h = d->height;
    struct uml_mailbox *box = (void *)frame;
    finish_read(d);
    int slot = acquire_frame(box, again);
    if (slot < 0) return JNI_TRUE;
    if (box->hardware[slot]) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, d->fbo[slot]);
        glBlitFramebuffer(0, 0, w, h, 0, h, w, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        /* XRGB scanouts do not define the high byte. SurfaceView uses RGBA. */
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        d->reading = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (!d->reading) glFinish();
        if (glGetError() != GL_NO_ERROR) {
            __atomic_store_n(&box->disable_hardware, 1, __ATOMIC_RELEASE);
            return JNI_FALSE;
        }
    } else {
        const void *pixels = (uint8_t *)frame + UML_HEADER + slot * w * h * 4;
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (!copy_texture(d->upload, 0, 0, 0, w, h, true)) return JNI_FALSE;
    }
    if (!eglSwapBuffers(d->egl, d->surface)) return JNI_FALSE;
    if (box->hardware[slot] && !d->shared_frame) {
        d->shared_frame = true;
        __android_log_print(ANDROID_LOG_INFO, "UmlGuest", "First shared GPU frame presented");
    }
    return JNI_TRUE;
}

JAVA(jboolean, present)(JNIEnv *env, jclass c, jobject surface, jlong frame, jlong buffers,
                        jboolean again, jint width, jint height) {
    (void)c;
    struct uml_mailbox *box = (void *)frame;
    int slot = acquire_frame(box, again);
    if (slot < 0) return JNI_TRUE;
    if (buffers) __atomic_store_n(&box->disable_hardware, 1, __ATOMIC_RELEASE);
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    ANativeWindow_Buffer buffer;
    if (!window) return JNI_FALSE;
    jboolean drawn = JNI_FALSE;
    if (!ANativeWindow_lock(window, &buffer, NULL)) {
        if (buffer.width == width && buffer.height == height &&
            (buffer.format == WINDOW_FORMAT_RGBA_8888 || buffer.format == WINDOW_FORMAT_RGBX_8888)) {
            const uint8_t *from = (const uint8_t *)frame + UML_HEADER + slot * width * height * 4;
            AHardwareBuffer *shared = buffers && box->hardware[slot]
                    ? ((struct slots *)buffers)->buffer[slot] : NULL;
            unsigned stride = width;
            void *pixels = NULL;
            if (!shared || !AHardwareBuffer_lock(shared, AHARDWAREBUFFER_USAGE_CPU_READ_RARELY,
                                                 -1, NULL, &pixels)) {
                if (shared) {
                    AHardwareBuffer_Desc desc;
                    AHardwareBuffer_describe(shared, &desc);
                    stride = desc.stride;
                    from = pixels;
                }
                for (int y = 0; y < height; ++y) {
                    uint32_t *row = (uint32_t *)buffer.bits + y * buffer.stride;
                    memcpy(row, from + y * stride * 4UL, width * 4);
                    if (shared) for (int x = 0; x < width; x++) row[x] |= 0xff000000;
                }
                if (shared) AHardwareBuffer_unlock(shared, NULL);
                drawn = JNI_TRUE;
            }
        }
        if (ANativeWindow_unlockAndPost(window)) drawn = JNI_FALSE;
    }
    ANativeWindow_release(window);
    return drawn;
}
