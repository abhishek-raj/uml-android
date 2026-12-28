package dev.rajab.umlapp;

import android.content.Context;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Collections;
import java.util.Timer;
import java.util.TimerTask;
import java.util.function.Consumer;

/** Boots a tiny guest inside this app to find out whether the phone can run UML. */
final class Check {
    private static final String[] TESTS = {"jit", "clock"};

    private Check() {}

    static boolean run(Context context, Consumer<String> log) {
        try {
            log.accept(phone());
            long page = Os.sysconf(OsConstants._SC_PAGESIZE);
            log.accept("Memory page size: " + page + " bytes");
            if (page != 4096) {
                log.accept("Android guests need 4096-byte pages.");
                return false;
            }
            long cores = Cores.fast();
            log.accept(cores == 0 ? "Using all CPU cores" : "Using CPU cores " + list(cores));
            boolean passed = true;
            for (String test : TESTS) passed &= boot(context, test, log);
            return passed;
        } catch (Exception e) {
            log.accept("Failed: " + e);
            return false;
        }
    }

    private static String phone() {
        return "Phone: " + Build.MODEL + ", Android " + Build.VERSION.RELEASE
                + ", kernel " + Os.uname().release;
    }

    /** Draws on the phone's GPU through VirGL in a separate process, without a guest. */
    static boolean graphics(Context context, Consumer<String> log) {
        log.accept(phone());
        String libs = context.getApplicationInfo().nativeLibraryDir;
        try {
            ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
            int pid;
            try {
                pid = Native.spawn(new String[]{libs + "/libuml-gpu.so", libs + "/libvirglrenderer.so"},
                        new String[]{"PATH=/system/bin", "TMPDIR=" + context.getCacheDir()},
                        context.getFilesDir().getPath(), pipe[1].getFd(), new int[0]);
            } catch (IOException e) {
                pipe[0].close();
                throw e;
            } finally {
                pipe[1].close();
            }
            Timer timer = new Timer(true);
            timer.schedule(new TimerTask() {
                @Override public void run() {
                    try {
                        Os.kill(pid, OsConstants.SIGKILL);
                    } catch (ErrnoException ignored) {}
                }
            }, 60000);
            try (BufferedReader in = new BufferedReader(new InputStreamReader(
                    new ParcelFileDescriptor.AutoCloseInputStream(pipe[0]), StandardCharsets.UTF_8))) {
                for (String line; (line = in.readLine()) != null;) log.accept(line);
            }
            timer.cancel();
            int status = Native.waitFor(pid);
            if (status != 0) log.accept("The graphics test ended with status " + status);
            return status == 0;
        } catch (IOException e) {
            log.accept("Failed: " + e);
            return false;
        }
    }

    private static String list(long mask) {
        StringBuilder out = new StringBuilder();
        for (int cpu = 0; cpu < 64; cpu++)
            if ((mask >> cpu & 1) != 0) out.append(out.length() == 0 ? "" : ", ").append(cpu);
        return out.toString();
    }

    private static boolean boot(Context context, String test, Consumer<String> log)
            throws Exception {
        File dir = new File(context.getFilesDir(), "check");
        dir.mkdirs();
        File initrd = new File(dir, "init.cpio");
        Uml.asset(context, "check.cpio", initrd);
        long start = System.nanoTime();
        Uml uml = new Uml(context, dir, Arrays.asList("mem=128M", "ncpus=2", "initrd=" + initrd,
                "rdinit=/init"), Collections.singletonList("--" + test));
        Timer timer = new Timer(true);
        timer.schedule(new TimerTask() {
            @Override public void run() {
                uml.kill();
            }
        }, 40000);
        boolean[] passed = {false};
        StringBuilder other = new StringBuilder();
        String wanted = "probe: " + (test.equals("jit") ? "JIT" : test) + " PASS";
        int status = uml.read(line -> {
            if (line.startsWith("probe: ") || line.startsWith("Userspace mode")) log.accept(line);
            else if (other.length() < 6000) other.append(line).append('\n');
            passed[0] |= line.equals(wanted);
        });
        timer.cancel();
        log.accept((passed[0] ? "PASS " : "FAIL ") + test + " in "
                + (System.nanoTime() - start) / 1000000 + " ms (exit " + status + ")");
        if (!passed[0]) log.accept(other.toString());
        return passed[0];
    }
}
