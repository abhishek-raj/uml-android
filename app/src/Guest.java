package dev.rajab.umlapp;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import android.view.Surface;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;

/** The Android guest. One runs at a time, for as long as its service is alive. */
final class Guest {
    enum State { STOPPED, PREPARING, BOOTING, RUNNING, STOPPING }

    interface Listener {
        void changed();
    }

    static final int WIDTH = 480, HEIGHT = 800;
    private static final String TAG = "UmlGuest";
    private static final int FRAME_FD_SIZE = 4096 + WIDTH * HEIGHT * 4;
    private static Guest instance;

    static synchronized Guest get(Context context) {
        if (instance == null) instance = new Guest(context.getApplicationContext());
        return instance;
    }

    final Image image;
    private final Context context;
    private final List<Listener> listeners = new CopyOnWriteArrayList<>();
    private final ArrayDeque<String> events = new ArrayDeque<>();
    private final Object frameLock = new Object();
    private volatile State state = State.STOPPED;
    private volatile String detail = "", error = "";
    private volatile Uml uml;
    private volatile boolean mounted, booted, stopRequested;
    private volatile Thread worker;
    private long frame;
    private File share;

    private Guest(Context context) {
        this.context = context;
        image = new Image(context);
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
    boolean start(Runnable finished) {
        return begin(() -> {
            image.dir.mkdirs();
            image.prepare((step, percent) -> set(State.PREPARING, step + " " + percent + "%"));
            if (!stopRequested) run();
        }, finished);
    }

    /** Deletes the guest's data, and optionally its system, while nothing can start it. */
    boolean erase(boolean system) {
        return begin(() -> {
            if (system) image.remove();
            else image.reset();
        }, () -> {});
    }

    private synchronized boolean begin(Task task, Runnable finished) {
        if (state != State.STOPPED || worker != null) return false;
        error = "";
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
        set(State.BOOTING, "Starting the kernel");
        long started = SystemClock.elapsedRealtime();
        share = new File(image.dir, "share");
        clear(share);
        share.mkdirs();
        File wakePath = new File(image.dir, "wake"), cow = new File(image.dir, "system.cow");
        Files.deleteIfExists(wakePath.toPath());
        Files.deleteIfExists(cow.toPath());
        Os.mkfifo(wakePath.getPath(), 0600);
        FileDescriptor wake = Os.open(wakePath.getPath(), OsConstants.O_RDWR
                | OsConstants.O_NONBLOCK | OsConstants.O_CLOEXEC, 0);
        mounted = booted = false;
        int frameFd = -1, passt = -1;
        int[] network = null;
        Thread input = null;
        try (android.os.ParcelFileDescriptor wakeFd = android.os.ParcelFileDescriptor.dup(wake);
             OutputStream log = new FileOutputStream(console())) {
            frameFd = Native.memfd("uml-display", FRAME_FD_SIZE);
            synchronized (frameLock) {
                frame = Native.map(frameFd);
            }
            network = Native.pair();
            List<String> dns = dns();
            passt = passt(network[1], dns);
            Native.close(network[1]);
            network[1] = -1;
            List<String> init = new ArrayList<>(Arrays.asList("qemu=1", "androidboot.hardware=redroid",
                    "androidboot.use_memfd=1", "androidboot.redroid_gpu_mode=guest",
                    "androidboot.redroid_width=" + WIDTH, "androidboot.redroid_height=" + HEIGHT,
                    "androidboot.redroid_dpi=160", "androidboot.redroid_fps=60",
                    "androidboot.uml_viewer=1", "androidboot.uml_mirror=1", "androidboot.uml_shm=" + (compatible() ? 1 : 2),
                    "androidboot.uml_persistent=1", "androidboot.uml_net=1",
                    "androidboot.redroid_net_ndns=" + dns.size()));
            for (int i = 0; i < dns.size(); i++)
                init.add("androidboot.redroid_net_dns" + (i + 1) + "=" + dns.get(i));
            Uml guest = new Uml(context, image.dir, Arrays.asList("mem=1024M", "ncpus=2", "umid=android",
                    "hostfs=" + share, "ubd0=" + cow + "," + image.root, "ubd1=" + image.data,
                    "root=/dev/ubda", "rootfstype=ext4", "rw", "printk.devkmsg=on", "ignore_loglevel",
                    "init=/uml-init", "ssl1=fd:" + wakeFd.getFd() + ",null",
                    "uml_display_fd=" + frameFd,
                    "vec0:transport=fd,fd=" + network[0] + ",depth=128,gro=0"), init,
                    wakeFd.getFd(), frameFd, network[0]);
            uml = guest;
            if (stopRequested) new Thread(() -> shutdown(guest), "uml-stop").start();
            Thread sender = input = new Thread(() -> send(wake), "uml-input");
            sender.setDaemon(true);
            sender.start();
            int helper = passt;
            Thread watch = new Thread(() -> {
                // The guest's network driver spins on a closed socket, so don't run on without passt.
                Native.waitFor(helper);
                if (uml == guest && !stopRequested) {
                    error = "The network helper stopped";
                    stop();
                }
            }, "uml-network");
            watch.setDaemon(true);
            watch.start();
            int status = guest.read(line -> {
                try {
                    log.write((line + "\n").getBytes(StandardCharsets.UTF_8));
                } catch (IOException ignored) {}
                watch(line, started);
            });
            // UML also exits with 0 when the guest powers itself off during startup.
            if (error.isEmpty() && !stopRequested && (status != 0 || !booted))
                error = "Android stopped unexpectedly (status " + status + ")";
        } finally {
            synchronized (this) {
                uml = null;
            }
            if (input != null) input.interrupt();
            if (passt > 0) try {
                Os.kill(passt, OsConstants.SIGTERM);
            } catch (ErrnoException ignored) {}
            if (network != null) for (int fd : network) if (fd >= 0) Native.close(fd);
            synchronized (frameLock) {
                if (frame != 0) Native.unmap(frame);
                frame = 0;
            }
            if (frameFd >= 0) Native.close(frameFd);
            Os.close(wake);
            Files.deleteIfExists(wakePath.toPath());
            Files.deleteIfExists(cow.toPath());
            clear(share);
        }
    }

    private void watch(String line, long started) {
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
            error = "Android could not start its display";
            stop();
        }
        if (state != State.BOOTING) return;
        if (event.equals("zygote running")) advance(State.BOOTING, "Starting Android");
        else if (event.equals("sys.boot_completed=1"))
            Log.i(TAG, "Boot completed in " + (SystemClock.elapsedRealtime() - started) + " ms");
        else if (event.equals("viewer connected")) advance(State.RUNNING, "");
    }

    private static void clear(File dir) {
        File[] files = dir.listFiles();
        if (files != null) for (File file : files) file.delete();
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

    /** Queues one touch or key for the guest. Only the latest move matters. */
    void input(String event) {
        if (state != State.RUNNING) return;
        synchronized (events) {
            String last = events.peekLast();
            if (last != null && last.startsWith("move ") && event.startsWith("move ")) events.pollLast();
            if (events.size() < 256) events.add(event);
            events.notifyAll();
        }
    }

    /** The guest reads one event file at a time and sleeps until its serial line wakes it. */
    private void send(FileDescriptor wake) {
        File event = new File(share, "event"), next = new File(share, "next");
        try {
            while (true) {
                String text;
                synchronized (events) {
                    while (events.isEmpty()) events.wait();
                }
                while (event.exists()) Thread.sleep(2);
                synchronized (events) {
                    text = events.poll();
                }
                if (text == null) continue;
                Files.write(next.toPath(), (text + "\n").getBytes(StandardCharsets.US_ASCII));
                if (!next.renameTo(event)) continue;
                try {
                    Os.write(wake, new byte[]{'\n'}, 0, 1);
                } catch (ErrnoException e) {
                    if (e.errno != OsConstants.EAGAIN) throw e;
                }
            }
        } catch (InterruptedException | IOException | ErrnoException e) {
            synchronized (events) {
                events.clear();
            }
        }
    }

    private boolean again;

    private android.content.SharedPreferences settings() {
        return context.getSharedPreferences("settings", Context.MODE_PRIVATE);
    }

    /** Whether Android draws every frame itself, instead of the faster display driver. */
    boolean compatible() {
        return settings().getBoolean("compatible_graphics", false);
    }

    /** Takes effect the next time Android starts. */
    void setCompatible(boolean on) {
        settings().edit().putBoolean("compatible_graphics", on).apply();
    }

    /** Shows the last frame again after a new surface appears. */
    void redraw() {
        synchronized (frameLock) {
            again = true;
        }
    }

    /** Draws the newest frame if one is ready. */
    boolean present(Surface surface) {
        synchronized (frameLock) {
            boolean drawn = frame != 0 && surface.isValid() && Native.present(surface, frame, again);
            if (drawn) again = false;
            return drawn;
        }
    }

    void stop() {
        synchronized (this) {
            if (stopRequested || state == State.STOPPED) return;
            stopRequested = true;
        }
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
        synchronized (this) {
            if (uml != guest) return;
            set(State.STOPPING, "Saving data");
        }
        String socket = image.dir + "/run/android/mconsole";
        try {
            // The console appears shortly after the kernel starts.
            for (int i = 0; uml == guest; i++) try {
                Native.mconsole(socket, "version");
                break;
            } catch (IOException e) {
                if (i == 40) throw e;
                Thread.sleep(250);
            }
            if (mounted) {
                // ReDroid ignores Android's own power-off request. Drain writes and
                // confirm that /data is read-only before halting.
                Native.mconsole(socket, "sysrq s");
                Native.mconsole(socket, "sysrq u");
                long deadline = SystemClock.elapsedRealtime() + 25000;
                while (!Native.mconsole(socket, "proc 1/mounts").contains("/dev/ubdb /data ext4 ro,")) {
                    if (SystemClock.elapsedRealtime() > deadline)
                        throw new IOException("Android's data could not be saved cleanly");
                    Thread.sleep(250);
                }
            }
            if (uml == guest) Native.mconsole(socket, "halt");
        } catch (IOException | InterruptedException e) {
            error = e.getMessage();
        }
        for (int i = 0; i < 60 && uml == guest; i++) SystemClock.sleep(250);
        if (uml == guest) guest.kill();
    }
}
