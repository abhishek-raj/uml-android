package dev.rajab.umlapp;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

/**
 * Keeps UML off the slowest host cores. Android clears the setting whenever it
 * moves the app between CPU groups, such as when it is minimized, so it has to
 * be put back for as long as the guest runs.
 */
final class Cores {
    private Cores() {}

    /** All but the slowest cluster, or 0 when too few faster cores remain. */
    static long fast() {
        long[] speed = new long[64];
        long slowest = Long.MAX_VALUE;
        for (int cpu = 0; cpu < 64; cpu++) {
            File base = new File("/sys/devices/system/cpu/cpu" + cpu);
            if (!base.isDirectory()) continue;
            try {
                speed[cpu] = Long.parseLong(new String(Files.readAllBytes(
                        new File(base, "cpufreq/cpuinfo_max_freq").toPath())).trim());
            } catch (IOException | NumberFormatException e) {
                return 0;
            }
            slowest = Math.min(slowest, speed[cpu]);
        }
        long mask = 0;
        for (int cpu = 0; cpu < 64; cpu++)
            if (speed[cpu] > slowest) mask |= 1L << cpu;
        return Long.bitCount(mask) >= 4 ? mask : 0;
    }

    /** UML's own threads, then the guest processes in its session. */
    private static List<Integer> threads(int pid) {
        List<Integer> out = new ArrayList<>();
        String[] tasks = new File("/proc/" + pid + "/task").list();
        if (tasks != null) for (String task : tasks) out.add(Integer.parseInt(task));
        String[] all = new File("/proc").list();
        if (all != null) for (String name : all) {
            if (!Character.isDigit(name.charAt(0))) continue;
            int other = Integer.parseInt(name);
            try {
                if (other != pid && session(other) == pid) out.add(other);
            } catch (IOException | RuntimeException ignored) {}
        }
        return out;
    }

    private static int session(int pid) throws IOException {
        String stat = new String(Files.readAllBytes(new File("/proc/" + pid + "/stat").toPath()));
        return Integer.parseInt(stat.substring(stat.lastIndexOf(')') + 2).split(" ")[3]);
    }

    static Thread keep(int pid, long mask) {
        Thread thread = new Thread(() -> {
            boolean again = true;
            while (new File("/proc/" + pid).exists()) {
                boolean changed = !Native.within(pid, mask);
                if (changed || again)
                    for (int tid : threads(pid)) Native.pin(tid, mask);
                // A second pass catches processes created during the first.
                again = changed;
                try {
                    Thread.sleep(1000);
                } catch (InterruptedException e) {
                    return;
                }
            }
        }, "uml-cores");
        thread.setDaemon(true);
        thread.start();
        return thread;
    }
}
