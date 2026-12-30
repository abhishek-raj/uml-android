package dev.rajab.umlapp;

import android.content.Context;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;

/** The process that draws a guest's OpenGL ES commands on the phone's GPU. */
final class Gpu {
    final File socket;
    private final int pid;
    private final CountDownLatch exited = new CountDownLatch(1);
    private boolean running = true;
    private volatile int status;

    private Gpu(int pid, File socket) {
        this.pid = pid;
        this.socket = socket;
        Thread watch = new Thread(() -> {
            status = Native.waitFor(pid);
            synchronized (this) {
                running = false;
            }
            Log.i("UmlGuest", "GPU helper exited with status " + status);
            exited.countDown();
        }, "uml-gpu");
        watch.setDaemon(true);
        watch.start();
    }

    /**
     * Null if this phone's GPU cannot be used. The reason is in gpu.log. With the shared
     * display and its frame signal in screen, it also gives the guest a monitor.
     */
    static Gpu start(Context context, File dir, int... screen) {
        String libs = context.getApplicationInfo().nativeLibraryDir;
        File socket = new File(dir, "gpu.sock");
        socket.delete();
        Gpu gpu;
        try (ParcelFileDescriptor log = ParcelFileDescriptor.open(new File(dir, "gpu.log"),
                ParcelFileDescriptor.MODE_CREATE | ParcelFileDescriptor.MODE_TRUNCATE
                        | ParcelFileDescriptor.MODE_WRITE_ONLY)) {
            List<String> command = new ArrayList<>(Arrays.asList(libs + "/libuml-gpu-device.so",
                    libs + "/libvirglrenderer.so", socket.getPath()));
            for (int fd : screen) command.add(String.valueOf(fd));
            int pid = Native.spawn(command.toArray(new String[0]),
                    new String[]{"PATH=/system/bin", "TMPDIR=" + context.getCacheDir()},
                    dir.getPath(), log.getFd(), screen);
            gpu = new Gpu(pid, socket);
        } catch (IOException e) {
            Log.e("UmlGuest", "Cannot start the GPU helper", e);
            return null;
        }
        for (int i = 0; i < 200 && gpu.exited.getCount() > 0; i++) {
            if (socket.exists()) return gpu;
            SystemClock.sleep(50);
        }
        gpu.stop();
        return null;
    }

    int status() {
        return status;
    }

    void onExit(Runnable action) {
        Thread thread = new Thread(() -> {
            try {
                exited.await();
                action.run();
            } catch (InterruptedException ignored) {}
        }, "uml-gpu-exit");
        thread.setDaemon(true);
        thread.start();
    }

    /** Does nothing once it has exited, because its PID may belong to another process. */
    synchronized void stop() {
        if (running) try {
            Os.kill(pid, OsConstants.SIGKILL);
        } catch (ErrnoException ignored) {}
        socket.delete();
    }
}
