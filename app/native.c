/* Process and memory primitives that Java cannot do by itself. */
#define _GNU_SOURCE
#include <android/native_window_jni.h>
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
enum { WIDTH = 480, HEIGHT = 800 };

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

JAVA(jlong, map)(JNIEnv *env, jclass c, jint fd) {
    (void)c;
    struct uml_mailbox *p = mmap(NULL, UML_VIDEO_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) {
        fail(env, "mmap");
        return 0;
    }
    p->front = UML_FRONT;
    return (jlong)p;
}

JAVA(void, unmap)(JNIEnv *env, jclass c, jlong frame) {
    (void)env; (void)c;
    munmap((void *)frame, UML_VIDEO_SIZE);
}

/* Keep the front slot until the next exchange, even across surface recreation. */
JAVA(jboolean, present)(JNIEnv *env, jclass c, jobject surface, jlong frame, jboolean again) {
    (void)c;
    struct uml_mailbox *box = (void *)frame;
    if (__atomic_load_n(&box->middle, __ATOMIC_ACQUIRE) & UML_DIRTY)
        box->front = __atomic_exchange_n(&box->middle, box->front & ~UML_DIRTY, __ATOMIC_ACQ_REL);
    else if (!again || !(box->front & UML_DIRTY))
        return JNI_TRUE; // nothing to retry
    ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
    ANativeWindow_Buffer buffer;
    if (!window) return JNI_FALSE;
    jboolean drawn = JNI_FALSE;
    if (!ANativeWindow_lock(window, &buffer, NULL)) {
        if (buffer.width == WIDTH && buffer.height == HEIGHT &&
            (buffer.format == WINDOW_FORMAT_RGBA_8888 || buffer.format == WINDOW_FORMAT_RGBX_8888)) {
            const uint8_t *from = (const uint8_t *)frame + UML_HEADER +
                    (box->front & ~UML_DIRTY) * UML_FRAME_SIZE;
            for (int y = 0; y < HEIGHT; ++y)
                memcpy((uint8_t *)buffer.bits + y * buffer.stride * 4UL, from + y * WIDTH * 4UL, WIDTH * 4);
            drawn = JNI_TRUE;
        }
        if (ANativeWindow_unlockAndPost(window)) drawn = JNI_FALSE;
    }
    ANativeWindow_release(window);
    return drawn;
}
