/* The mailbox owns the slots; neither process reuses one while the other draws. */
#pragma once
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <stdbool.h>

static inline AHardwareBuffer *allocate_slot(unsigned width, unsigned height) {
    AHardwareBuffer_Desc desc = {.width = width, .height = height, .layers = 1,
        .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
        .usage = AHARDWAREBUFFER_USAGE_GPU_FRAMEBUFFER | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                 AHARDWAREBUFFER_USAGE_CPU_READ_RARELY};
    AHardwareBuffer *buffer = NULL;
    return AHardwareBuffer_allocate(&desc, &buffer) ? NULL : buffer;
}

/* The caller owns the current context and the returned framebuffer. */
static GLuint import_slot(AHardwareBuffer *buffer) {
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC client = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)
        eglGetProcAddress("eglGetNativeClientBufferANDROID");
    PFNEGLCREATEIMAGEKHRPROC create = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC attach =
        (PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)
        eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    if (!client || !create || !destroy || !attach) return 0;
    EGLDisplay d = eglGetCurrentDisplay();
    EGLint attrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    EGLImageKHR image = create(d, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, client(buffer), attrs);
    if (!image) return 0;
    GLint oldDraw, oldRead, oldBuffer;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &oldBuffer);
    GLuint fbo, rb;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    attach(GL_RENDERBUFFER, image);
    destroy(d, image);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, oldRead);
    glBindRenderbuffer(GL_RENDERBUFFER, oldBuffer);
    glDeleteRenderbuffers(1, &rb);
    if (ok && glGetError() == GL_NO_ERROR) return fbo;
    glDeleteFramebuffers(1, &fbo);
    return 0;
}

static inline bool copy_texture(GLuint texture, GLuint target, int x, int y, int width, int height,
                         bool flip) {
    GLint oldDraw, oldRead;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &oldDraw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldRead);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLuint source;
    glGenFramebuffers(1, &source);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    bool ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(x, y, x + width, y + height, 0, flip ? height : 0,
                          width, flip ? 0 : height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        /* Complete the write before handing the slot to another process. */
        glFinish();
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, oldRead);
    glDeleteFramebuffers(1, &source);
    return ok && glGetError() == GL_NO_ERROR;
}
