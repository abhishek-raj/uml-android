package dev.rajab.umlapp;

import android.view.Surface;

import java.io.IOException;

final class Native {
    static {
        System.loadLibrary("umlapp");
    }

    private Native() {}

    static native int memfd(String name, long size) throws IOException;
    static native int spawn(String[] argv, String[] env, String dir, int output, int[] keep)
            throws IOException;
    static native int waitFor(int pid);
    static native String property(String name);
    static native boolean within(int tid, long mask);
    static native void pin(int tid, long mask);
    static native int[] soundPipe() throws IOException;
    static native int[] pair() throws IOException;
    static native void close(int fd);
    static synchronized native String mconsole(String socket, String command) throws IOException;
    static native long map(int fd, int width, int height) throws IOException;
    static native void unmap(long frame, int bytes);
    static native void input(long frame, int fd, String command) throws IOException;
    static native boolean trimCache(int fd);
    static native int frameSignal() throws IOException;
    static native void wake(int fd);
    static native void awaitFrame(int fd) throws IOException;
    static native boolean present(Surface surface, long frame, long buffers, boolean again, int width, int height);
    static native long shareBuffers(int socket, int width, int height);
    static native void releaseBuffers(long buffers);
    static native long openDisplay(Surface surface, long buffers, boolean encoder);
    static native void closeDisplay(long display);
    static native boolean drawDisplay(long display, long frame, boolean again);
}
