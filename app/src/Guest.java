package dev.rajab.umlapp;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.util.Log;
import android.view.Surface;
import android.widget.Toast;

import java.io.DataOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.TimeZone;
import java.util.concurrent.CopyOnWriteArrayList;

/** The Android guest. One runs at a time, for as long as its service is alive. */
final class Guest {
    enum State { STOPPED, PREPARING, BOOTING, RUNNING, STOPPING }

    interface Listener {
        void changed();
    }

    private static final String TAG = "UmlGuest";
    private static Guest instance;

    static synchronized Guest get(Context context) {
        if (instance == null) instance = new Guest(context.getApplicationContext());
        return instance;
    }

    private final Image android12, android16, alpine;
    private volatile Image image;
    private final Context context;
    private final List<Listener> listeners = new CopyOnWriteArrayList<>();
    private final Object inputLock = new Object();
    private int inputFd = -1;
    private final Object frameLock = new Object();
    private volatile State state = State.STOPPED;
    private volatile String detail = "", error = "", notice = "";
    private volatile Uml uml;
    private int memoryLimit;
    private volatile ClipboardLink clipboard;

    ClipboardLink clipboard() {
        return clipboard;
    }
    private volatile boolean mounted, booted, stopRequested;
    private volatile Thread worker;
    private long frame;
    private Settings.Resolution frameSize;
    private long buffers;
    private int signal = -1;
    private long generation;
    private boolean rendering;
    private volatile VideoStream stream;
    private volatile Uml installing; // The guest that an app is being installed in.

    private Guest(Context context) {
        this.context = context;
        android12 = new Image(context, Image.Release.ANDROID_12);
        android16 = new Image(context, Image.Release.ANDROID_16);
        alpine = new Image(context, Image.Release.ALPINE);
        int selected = context.getSharedPreferences("guest", Context.MODE_PRIVATE).getInt("selected", 12);
        image = selected == Image.Release.ALPINE.number ? alpine : selected == 16 ? android16 : android12;
    }

    Image selected() {
        return image;
    }

    Image forRelease(Image.Release release) {
        return release == Image.Release.ALPINE ? alpine
                : release == Image.Release.ANDROID_16 ? android16 : android12;
    }

    synchronized void select(Image.Release release) {
        if (state != State.STOPPED || worker != null) return;
        image = forRelease(release);
        context.getSharedPreferences("guest", Context.MODE_PRIVATE)
                .edit().putInt("selected", release.number).apply();
        error = notice = "";
        set(State.STOPPED, "");
    }

    State state() {
        return state;
    }

    String detail() {
        return detail;
    }

    String error() {
        return error;
    }

    /** Something the user should know about a guest that still runs. */
    String notice() {
        return notice;
    }

    File console() {
        return new File(image.dir, "boot.log");
    }

    void add(Listener listener) {
        listeners.add(listener);
    }

    void remove(Listener listener) {
        listeners.remove(listener);
    }

    private void set(State next, String text) {
        state = next;
        detail = text;
        Log.i(TAG, next + " " + text);
        for (Listener listener : listeners) listener.changed();
    }

    private interface Task {
        void run() throws Exception;
    }

    /** Runs the guest on its own thread. Returns false if something else is in progress. */
    synchronized boolean start(int release, Runnable finished) {
        if (release != image.release.number) return false;
        return begin(() -> {
            image.dir.mkdirs();
            image.prepare((step, percent) -> set(State.PREPARING, step + " " + percent + "%"));
            if (!stopRequested) run();
        }, finished);
    }

    /** Deletes the guest's data, and optionally its system, while nothing can start it. */
    synchronized boolean erase(Image target, boolean system) {
        if (target != image) return false;
        return begin(() -> {
            if (system) image.remove();
            else image.reset();
        }, () -> {});
    }

    private synchronized boolean begin(Task task, Runnable finished) {
        if (state != State.STOPPED || worker != null) return false;
        error = notice = "";
        stopRequested = false;
        image.begin();
        set(State.PREPARING, "");
        worker = new Thread(() -> {
            try {
                task.run();
            } catch (Exception e) {
                Log.e(TAG, "Guest failed", e);
                error = e.getMessage() != null ? e.getMessage() : e.toString();
            } finally {
                synchronized (this) {
                    worker = null;
                    set(State.STOPPED, "");
                }
                finished.run();
            }
        }, "uml-guest");
        worker.start();
        return true;
    }

    private void run() throws IOException, ErrnoException {
        Settings settings = image.settings;
        Settings.Resolution size = settings.resolution();
        int frameBytes = 4096 + 12 * size.width * size.height;
        set(State.BOOTING, "Starting the kernel");
        long started = SystemClock.elapsedRealtime();
        File share = new File(image.dir, "share");
        clear(share);
        share.mkdirs();
        File cow = new File(image.dir, "system.cow");
        Files.deleteIfExists(cow.toPath());
        mounted = booted = false;
        int frameFd = -1, passt = -1;
        Gpu gpu = null;
        Sound sound = null;
        int[] network = null;
        int[] input = null;
        try (OutputStream log = new FileOutputStream(console())) {
            frameFd = Native.memfd("uml-display", frameBytes);
            synchronized (frameLock) {
                frame = Native.map(frameFd, size.width, size.height);
                frameSize = size;
                signal = Native.frameSignal();
                frameLock.notifyAll();
            }
            input = Native.pair();
            network = Native.pair();
            sound = new Sound();
            List<String> dns = dns();
            passt = passt(network[1], dns);
            Native.close(network[1]);
            network[1] = -1;
            Settings.Graphics graphics = settings.graphics();
            if (graphics == Settings.Graphics.GPU) {
                if (settings.sharedGpu()) {
                    int[] pair = Native.pair();
                    long shared = 0;
                    try {
                        shared = Native.shareBuffers(pair[0], size.width, size.height);
                        if (shared != 0) gpu = Gpu.start(context, image.dir, frameFd, signal, pair[1]);
                        if (gpu != null) {
                            synchronized (frameLock) {
                                buffers = shared;
                            }
                            shared = 0;
                        }
                    } finally {
                        if (shared != 0) Native.releaseBuffers(shared);
                        Native.close(pair[0]);
                        Native.close(pair[1]);
                    }
                    if (gpu == null) notice = "Shared buffers unavailable. Using regular GPU mode.";
                }
                if (gpu == null) {
                    gpu = image.alpine() ? Gpu.start(context, image.dir, frameFd, signal)
                            : Gpu.start(context, image.dir);
                }
                if (gpu == null) {
                    graphics = Settings.Graphics.FAST;
                    notice = "The GPU could not start, so " + image.release
                            + " is drawing on the CPU this time.";
                }
            }
            List<String> init = new ArrayList<>(Arrays.asList("qemu=1", "androidboot.hardware=redroid",
                    "androidboot.use_memfd=1",
                    "androidboot.redroid_gpu_mode=" + (gpu != null ? "host" : "guest"),
                    "androidboot.redroid_width=" + size.width, "androidboot.redroid_height=" + size.height,
                    "androidboot.redroid_dpi=160", "androidboot.redroid_fps=60",
                    "androidboot.uml_viewer=1", "androidboot.uml_mirror=1",
                    "androidboot.uml_shm=" + (graphics == Settings.Graphics.COMPATIBLE ? 1 : 2),
                    "androidboot.uml_input=1", "androidboot.uml_audio=1",
                    "androidboot.uml_persistent=1", "androidboot.uml_net=1",
                    "androidboot.redroid_net_ndns=" + dns.size()));
            for (int i = 0; i < dns.size(); i++)
                init.add("androidboot.redroid_net_dns" + (i + 1) + "=" + dns.get(i));
            if (gpu != null) init.add("androidboot.redroid_gpu_node=/dev/dri/renderD128");
            int memory = settings.memory() != 0 ? settings.memory() : settings.automaticMemory();
            memoryLimit = memory;
            Log.i(TAG, image.release + ": using " + memory + " MB and "
                    + settings.cores() + " cores, graphics " + graphics + ", " + size);
            if (image.alpine()) {
                init.clear();
                for (String server : dns) init.add("dns=" + server);
                init.add("zone=" + TimeZone.getDefault().getID());
                if (settings.compressedSwap()) init.add("zram=" + Math.min(512, memory / 4));
            }
            List<String> kernel = new ArrayList<>(Arrays.asList("mem=" + memory + "M", "ncpus=" + settings.cores(), "umid=android",
                    "uml_reclaim=" + (settings.reclaim() ? 1 : 0),
                    "mutex.turnstile_spin=" + (settings.sleepOnContention() ? 0 : 1),
                    "hostfs=" + share, "root=/dev/ubda", "rootfstype=ext4", "rw", "printk.devkmsg=on", "ignore_loglevel",
                    "init=/uml-init", "uml_input_fd=" + input[1],
                    "uml_audio_fd=" + sound.guestEnd(),
                    "uml_display_fd=" + frameFd, "uml_ready_fd=" + signal,
                    "vec0:transport=fd,fd=" + network[0] + ",depth=128,gro=0"));
            if (image.alpine()) Collections.addAll(kernel, "ubd0=" + image.root, "uml_size=" + size,
                    gpu != null ? "uml_desktop=gpu" : "uml_desktop");
            else Collections.addAll(kernel, "ubd0=" + cow + "," + image.root, "ubd1=" + image.data);
            if (gpu != null) kernel.add("virtio_uml.device=" + gpu.socket + ":16");
            int[] keep = {input[1], frameFd, signal, network[0], sound.guestEnd()};
            if (image.alpine()) {
                clipboard = new ClipboardLink();
                kernel.add("ssl0=fd:" + clipboard.guestEnd());
                keep = Arrays.copyOf(keep, keep.length + 1);
                keep[keep.length - 1] = clipboard.guestEnd();
            }
            Uml guest = new Uml(context, image.dir, kernel, init, keep);
            if (clipboard != null) clipboard.started();
            sound.play();
            Native.close(input[1]);
            input[1] = -1;
            synchronized (inputLock) {
                inputFd = input[0];
            }
            synchronized (this) {
                uml = guest;
                if (stopRequested) new Thread(() -> shutdown(guest), "uml-stop").start();
            }
            int helper = passt;
            Thread watch = new Thread(() -> {
                // The guest's network driver spins on a closed socket, so don't run on without passt.
                int code = Native.waitFor(helper);
                Log.i(TAG, "Network helper exited with status " + code);
                if (uml == guest && !stopRequested) {
                    error = reason("The network helper", code);
                    stop();
                }
            }, "uml-network");
            watch.setDaemon(true);
            watch.start();
            Gpu helperGpu = gpu;
            if (gpu != null) gpu.onExit(() -> {
                // It also exits just before a guest that has stopped by itself.
                SystemClock.sleep(1000);
                if (uml == guest && !stopRequested) {
                    error = reason("The GPU helper", helperGpu.status())
                            + (killed(helperGpu.status()) ? "" : " If this happens again, choose Graphics: Fast.");
                    stop();
                }
            });
            int status = guest.read(line -> {
                try {
                    log.write((line + "\n").getBytes(StandardCharsets.UTF_8));
                } catch (IOException ignored) {}
                watch(line, started);
            });
            // UML also exits with 0 when the guest powers itself off during startup.
            if (error.isEmpty() && !stopRequested && (status != 0 || !booted))
                error = reason(image.release.toString(), status);
        } finally {
            stopStream();
            synchronized (this) {
                if (installing()) notice = "";
                uml = null;
            }
            synchronized (inputLock) {
                inputFd = -1;
                if (input != null) for (int fd : input) if (fd >= 0) Native.close(fd);
            }
            if (passt > 0) try {
                Os.kill(passt, OsConstants.SIGTERM);
            } catch (ErrnoException ignored) {}
            if (clipboard != null) {
                clipboard.close();
                clipboard = null;
            }
            if (gpu != null) gpu.stop();
            if (sound != null) sound.stop();
            if (network != null) for (int fd : network) if (fd >= 0) Native.close(fd);
            synchronized (frameLock) {
                if (signal >= 0) {
                    Native.wake(signal);
                    Native.close(signal);
                    signal = -1;
                    generation++;
                }
                if (frame != 0) Native.unmap(frame, frameBytes);
                if (buffers != 0) Native.releaseBuffers(buffers);
                buffers = 0;
                frame = 0;
            }
            if (frameFd >= 0) Native.close(frameFd);
            Files.deleteIfExists(cow.toPath());
            clear(share);
        }
    }

    private static boolean killed(int status) {
        return status == 128 + OsConstants.SIGKILL;
    }

    private String reason(String what, int status) {
        if (!killed(status)) return what + " stopped unexpectedly (status " + status + ").";
        if (ProcessLimit.active(context))
            return what + " was stopped by your phone, probably because it limits background "
                    + "processes. " + ProcessLimit.fix();
        return what + " was stopped by your phone, probably to free memory"
                + (ProcessLimit.detectable() ? "" : " or because it limits background processes")
                + ". Close other apps, "
                + "or choose less memory for Android.";
    }

    private void watch(String line, long started) {
        if (line.contains("uml-reclaim:")) Log.i(TAG, line);
        if (line.startsWith("uml-android: zram ")) {
            Log.i(TAG, line);
            if (line.endsWith("unavailable")) notice = "Compressed swap unavailable; continuing without it.";
        }
        if (!line.startsWith("uml-android: ")) return;
        String event = line.substring(13).trim();
        if (event.startsWith("persistent /data mounted")) {
            mounted = true;
            Log.i(TAG, event);
        }
        if (event.startsWith("cannot mount persistent /data"))
            error = "Android could not open its data disk. Nothing was changed. Check that the "
                    + "phone has free storage before trying Reset, which erases it.";
        if (event.equals("sys.boot_completed=1")) booted = true;
        if (event.equals("shared display failed")) {
            // This can come after "viewer connected".
            error = image.release + " could not start its display";
            stop();
        }
        if (event.startsWith("failed: ")) {
            error = event.substring(8);
            stop();
        }
        if (state != State.BOOTING) return;
        if (event.startsWith("step ")) advance(State.BOOTING, event.substring(5));
        else if (event.equals("zygote running")) advance(State.BOOTING, "Starting Android");
        else if (event.equals("sys.boot_completed=1"))
            Log.i(TAG, "Boot completed in " + (SystemClock.elapsedRealtime() - started) + " ms");
        else if (event.equals("viewer connected")) advance(State.RUNNING, "");
    }

    private static void clear(File dir) {
        File[] files = dir.listFiles();
        if (files != null) for (File file : files) Installer.delete(file);
    }

    private List<String> dns() {
        List<String> out = new ArrayList<>();
        ConnectivityManager manager = context.getSystemService(ConnectivityManager.class);
        LinkProperties link = manager.getLinkProperties(manager.getActiveNetwork());
        if (link != null) for (InetAddress server : link.getDnsServers())
            if (server instanceof Inet4Address && out.size() < 2) out.add(server.getHostAddress());
        if (out.isEmpty()) Collections.addAll(out, "1.1.1.1", "8.8.8.8");
        return out;
    }

    /** No inbound ports, and no route to services on the phone's own loopback. */
    private int passt(int socket, List<String> dns) throws IOException {
        List<String> argv = new ArrayList<>(Arrays.asList(
                context.getApplicationInfo().nativeLibraryDir + "/libpasst.so",
                "--fd", String.valueOf(socket), "--foreground", "--quiet", "--ipv4-only",
                "--address", "10.0.2.15", "--netmask", "24", "--gateway", "10.0.2.2",
                "--no-map-gw", "--tcp-ports", "none", "--udp-ports", "none"));
        for (String server : dns) Collections.addAll(argv, "--dns", server);
        String[] env = {"PATH=/system/bin", "TMPDIR=" + context.getCacheDir(), "PASST_RAW_L2=1",
                "PASST_NO_SANDBOX=1", "PASST_FORCE_LOCAL=1"};
        try (android.os.ParcelFileDescriptor log = android.os.ParcelFileDescriptor.open(
                new File(image.dir, "network.log"), android.os.ParcelFileDescriptor.MODE_CREATE
                        | android.os.ParcelFileDescriptor.MODE_TRUNCATE
                        | android.os.ParcelFileDescriptor.MODE_WRITE_ONLY)) {
            return Native.spawn(argv.toArray(new String[0]), env, image.dir.getPath(), log.getFd(),
                    new int[]{socket});
        }
    }

    /** The guest drains the shared queue on an interrupt, without event files. */
    void input(String event) {
        synchronized (inputLock) {
            if (state != State.RUNNING || inputFd < 0) return;
            try {
                Native.input(frame, inputFd, event);
            } catch (IOException e) {
                Log.e(TAG, "Guest input failed", e);
            }
        }
    }

    boolean trimCache() {
        synchronized (inputLock) {
            return state == State.RUNNING && inputFd >= 0 && image.settings.reclaim()
                    && Native.trimCache(inputFd);
        }
    }

    boolean installing() {
        return installing != null && installing == uml;
    }

    /** Installs an app from the phone. Progress and the result appear as a notice. */
    synchronized void install(Uri uri) {
        Uml guest = uml;
        if (installing() || image.alpine() || guest == null || state != State.RUNNING) return;
        installing = guest;
        File share = new File(image.dir, "share");
        new Thread(() -> {
            String name = Installer.name(context.getContentResolver(), uri);
            String result;
            report(guest, "Installing " + name + "…");
            try {
                String problem = Installer.install(context.getContentResolver(), uri, share,
                        () -> uml == guest && !stopRequested);
                result = problem == null ? "Installed " + name + "."
                        : "Could not install " + name + ": " + problem;
            } catch (IOException | RuntimeException e) {
                Log.e(TAG, "Install failed", e);
                result = "Could not install " + name + ": " + e.getMessage();
            }
            synchronized (this) {
                if (installing == guest) installing = null;
            }
            Log.i(TAG, result);
            String text = result;
            context.getMainExecutor().execute(
                    () -> Toast.makeText(context, text, Toast.LENGTH_LONG).show());
            report(guest, result);
        }, "uml-install").start();
    }

    /** Not for a later guest, whose own notice this would replace. */
    private synchronized void report(Uml guest, String text) {
        if (uml != guest) return;
        notice = text;
        for (Listener listener : listeners) listener.changed();
    }

    /** Interrupting Java alone cannot wake a native eventfd read. */
    void wakeRenderer() {
        synchronized (frameLock) {
            if (signal >= 0) Native.wake(signal);
        }
    }

    /** A private descriptor keeps the wait valid even if the guest exits. */
    void render(Surface surface) throws IOException, InterruptedException {
        stopStream();
        ParcelFileDescriptor waitFd;
        Settings.Resolution size;
        long session;
        synchronized (frameLock) {
            // Two overlapping activities must not consume one another's stop wakeup.
            while (signal < 0 || rendering) frameLock.wait();
            waitFd = ParcelFileDescriptor.fromFd(signal);
            size = frameSize;
            session = generation;
            rendering = true;
        }
        long display = 0;
        boolean fallback = false;
        try (ParcelFileDescriptor ready = waitFd) {
            boolean again = true;
            while (!Thread.currentThread().isInterrupted()) {
                synchronized (frameLock) {
                    if (generation != session || !surface.isValid()) return;
                    // Android's tagged native pointers can be negative Java longs.
                    if (buffers != 0 && display == 0 && !fallback) {
                        display = Native.openDisplay(surface, buffers, false);
                        fallback = display == 0;
                    }
                    if (display != 0 && !Native.drawDisplay(display, frame, again)) {
                        Native.closeDisplay(display);
                        display = 0;
                        fallback = true;
                        again = true;
                    }
                    again = display == 0 && !Native.present(surface, frame, buffers, again, size.width, size.height);
                }
                if (again) Thread.sleep(16); // retry a failed window lock, not an idle display
                else if (!Thread.currentThread().isInterrupted()) Native.awaitFrame(ready.getFd());
            }
        } finally {
            if (display != 0) Native.closeDisplay(display);
            synchronized (frameLock) {
                rendering = false;
                frameLock.notifyAll();
            }
        }
    }

    VideoStream stream() {
        return stream;
    }

    String memoryStatus() throws IOException {
        Uml running = uml;
        if (running == null || state != State.RUNNING) return null;
        String[] values = Native.mconsole(image.dir + "/run/android/mconsole", "proc uml_ram")
                .trim().split("\\s+");
        if (running != uml || state != State.RUNNING || values.length < 4) return null;
        try {
            // The memfd length also includes UML's reserved address gap, not usable RAM.
            String usage = (Long.parseLong(values[0]) / 1024) + " MiB backed / " +
                    memoryLimit + " MiB limit\n" +
                    (Long.parseLong(values[2]) / 1024) + " MiB available in guest  ·  Reclaim " +
                    (values[3].equals("1") ? "on" : "off");
            if (values.length >= 6 && Long.parseLong(values[4]) > 0)
                usage += "\nCache trims: " + values[4] + "  ·  " + (Long.parseLong(values[5]) / 1024)
                        + " MiB freed in guest since boot";
            if (values.length >= 8 && Long.parseLong(values[7]) > 0)
                usage += "\nSwap: " + (Long.parseLong(values[6]) / 1024) + " / "
                        + ((Long.parseLong(values[7]) + 1023) / 1024) + " MiB";
            return usage;
        } catch (NumberFormatException e) {
            throw new IOException("Invalid memory counters", e);
        }
    }

    synchronized void startStream(boolean interactive) throws IOException {
        if (stream != null || stopRequested || state != State.RUNNING) return;
        long session;
        synchronized (frameLock) {
            if (rendering || buffers == 0) throw new IOException("Shared GPU buffers are required.");
            session = generation;
        }
        byte[] page = null;
        if (interactive) {
            try (InputStream file = context.getAssets().open("alpine.html")) {
                java.io.ByteArrayOutputStream bytes = new java.io.ByteArrayOutputStream();
                byte[] chunk = new byte[4096];
                int count;
                while ((count = file.read(chunk)) > 0) bytes.write(chunk, 0, count);
                page = bytes.toByteArray();
            }
        }
        VideoStream video = new VideoStream(frameSize, page);
        stream = video;
        new Thread(() -> {
            try {
                video.serve(this, session);
            } catch (IOException | RuntimeException e) {
                synchronized (this) {
                    if (stream == video) notice = "Video stream stopped: " + e.getMessage();
                }
            } finally {
                synchronized (this) {
                    if (stream == video) stopStream();
                }
            }
        }, "uml-stream").start();
        for (Listener listener : listeners) listener.changed();
    }

    synchronized void stopStream() {
        if (stream == null) return;
        VideoStream active = stream;
        if (active.interactive()) input("cancel");
        stream = null;
        active.close();
        wakeRenderer();
        for (Listener listener : listeners) listener.changed();
    }

    synchronized void streamInput(VideoStream video, String command) {
        if (stream == video && video.interactive()) input(command);
    }

    synchronized void streamFailure(VideoStream video, Exception e) {
        if (stream != video) return;
        notice = "Video stream stopped: " + e.getMessage();
        stopStream();
    }

    void streamFrames(VideoStream video, long session, DataOutputStream out) throws IOException, InterruptedException {
        Settings.Resolution size;
        ParcelFileDescriptor events;
        synchronized (frameLock) {
            if (stream != video || session != generation || rendering) return;
            events = ParcelFileDescriptor.fromFd(signal);
            rendering = true;
            size = frameSize;
        }
        try (ParcelFileDescriptor ready = events; VideoEncoder encoder = new VideoEncoder(size)) {
            StructPollfd event = new StructPollfd();
            event.fd = ready.getFileDescriptor();
            event.events = (short) OsConstants.POLLIN;
            StructPollfd[] poll = {event};
            long display = 0;
            long refreshAt = 0;
            try {
                while (stream == video && state == State.RUNNING) {
                    long tick = SystemClock.elapsedRealtime();
                    synchronized (frameLock) {
                        if (session != generation || video != stream) return;
                        if (display == 0) display = Native.openDisplay(encoder.surface, buffers, true);
                        // Keep an idle connection alive without encoding 30 identical frames/s.
                        boolean refresh = tick >= refreshAt;
                        if (refresh) encoder.requestKeyFrame();
                        if (display == 0 || !Native.drawDisplay(display, frame, refresh))
                            throw new IOException("Cannot draw to the video surface.");
                        if (refresh) refreshAt = tick + 1000;
                    }
                    while (video == stream && encoder.drain(out, 1000, video.interactive())) {}
                    long delay = tick + 33 - SystemClock.elapsedRealtime();
                    if (delay > 0) Thread.sleep(delay);
                    // Wake on new content; periodically drain delayed codec output even when idle.
                    if (video == stream && Os.poll(poll, 100) > 0) Native.awaitFrame(ready.getFd());
                }
            } catch (ErrnoException e) {
                throw new IOException("Cannot wait for a guest frame", e);
            } finally {
                if (display != 0) Native.closeDisplay(display);
            }
        } finally {
            synchronized (frameLock) {
                rendering = false;
                frameLock.notifyAll();
            }
        }
    }

    /** Encode the retained frame only. Do not compete with a running screen for slots. */
    String checkEncoder() throws IOException {
        Settings.Resolution size;
        long session;
        synchronized (frameLock) {
            if (stream != null || rendering || buffers == 0 || state != State.RUNNING)
                throw new IOException("Close the viewer and start Alpine with Shared GPU buffers.");
            size = frameSize;
            session = generation;
        }
        try (VideoEncoder encoder = new VideoEncoder(size)) {
            synchronized (frameLock) {
                if (stream != null || rendering || session != generation || state != State.RUNNING)
                    throw new IOException("The guest display is busy.");
                long display = Native.openDisplay(encoder.surface, buffers, true);
                if (display == 0) throw new IOException("Cannot open the encoder surface.");
                try {
                    if (!Native.drawDisplay(display, frame, true))
                        throw new IOException("Cannot draw to the encoder surface.");
                } finally {
                    Native.closeDisplay(display);
                }
            }
            return encoder.checkFrame();
        }
    }

    synchronized void stop() {
        if (stopRequested || state == State.STOPPED) return;
        stopRequested = true;
        stopStream();
        Uml guest = uml;
        if (guest == null) {
            image.cancel(); // run() checks stopRequested once the guest exists.
            return;
        }
        new Thread(() -> shutdown(guest), "uml-stop").start();
    }

    /** Boot progress must not overwrite a stop that is already under way. */
    private synchronized void advance(State next, String text) {
        if (!stopRequested && uml != null) set(next, text);
    }

    private void shutdown(Uml guest) {
        String socket;
        synchronized (this) {
            if (uml != guest) return;
            socket = image.dir + "/run/android/mconsole";
            set(State.STOPPING, "Saving data");
        }
        try {
            // The console appears shortly after the kernel starts.
            for (int i = 0; uml == guest; i++) try {
                Native.mconsole(socket, "version");
                break;
            } catch (IOException e) {
                if (i == 40) throw e;
                Thread.sleep(250);
            }
            if (uml == guest && mounted && image.alpine()) {
                // Lets the desktop close its programs. It may still be installing instead.
                Native.mconsole(socket, "cad");
                for (int i = 0; i < 40 && uml == guest; i++) Thread.sleep(250);
            }
            if (uml == guest && mounted) {
                // ReDroid ignores Android's own power-off request. Drain writes and
                // confirm that /data is read-only before halting.
                Native.mconsole(socket, "sysrq s");
                Native.mconsole(socket, "sysrq u");
                String disk = image.alpine() ? "/dev/root / ext4 ro," : "/dev/ubdb /data ext4 ro,";
                long deadline = SystemClock.elapsedRealtime() + 25000;
                while (!Native.mconsole(socket, "proc 1/mounts").contains(disk)) {
                    if (SystemClock.elapsedRealtime() > deadline)
                        throw new IOException(image.release + "'s data could not be saved cleanly");
                    Thread.sleep(250);
                }
            }
            if (uml == guest) Native.mconsole(socket, "halt");
        } catch (IOException | InterruptedException e) {
            synchronized (this) {
                if (uml == guest) error = e.getMessage();
            }
        }
        for (int i = 0; i < 60 && uml == guest; i++) SystemClock.sleep(250);
        if (uml == guest) guest.kill();
    }
}
