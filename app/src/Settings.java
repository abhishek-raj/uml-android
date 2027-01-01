package dev.rajab.umlapp;

import android.app.ActivityManager;
import android.content.Context;
import android.content.SharedPreferences;

/** The user's choices. Each takes effect the next time Android starts. */
final class Settings {
    enum Resolution {
        COMPACT(480, 800), PORTRAIT(720, 1280), LANDSCAPE(1280, 720),
        TABLET(1440, 1080), FULL_HD(1920, 1080);

        final int width, height;

        Resolution(int width, int height) {
            this.width = width;
            this.height = height;
        }

        @Override public String toString() {
            return width + "x" + height;
        }
    }

    Resolution resolution() {
        if (alpine) {
            String value = saved.getString("resolution", "");
            for (Resolution size : Resolution.values())
                if (size.name().equals(value)) return size;
        }
        return Resolution.COMPACT;
    }

    void setResolution(Resolution size) {
        saved.edit().putString("resolution", size.name()).apply();
    }

    enum Graphics {
        GPU("GPU (experimental)"), FAST("Fast"), COMPATIBLE("Compatible");

        final String label;

        Graphics(String label) {
            this.label = label;
        }
    }

    /** In MB. 0 chooses from the phone's memory at each start. */
    static final int[] MEMORY = {0, 1024, 1536, 2048, 3072};
    /** The kernel is built for at most four. */
    static final int[] CORES = {1, 2, 3, 4};

    private final Context context;
    private final SharedPreferences saved;
    private final boolean android16, alpine;

    Settings(Context context, Image.Release release) {
        this.context = context;
        android16 = release == Image.Release.ANDROID_16;
        alpine = release == Image.Release.ALPINE;
        saved = context.getSharedPreferences(android16 ? "settings-16" : alpine ? "settings-alpine"
                : "settings", Context.MODE_PRIVATE);
    }

    private ActivityManager.MemoryInfo phone() {
        ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
        context.getSystemService(ActivityManager.class).getMemoryInfo(info);
        return info;
    }

    /** Leave Android at least its low-memory threshold and a safety margin. */
    int automaticMemory() {
        ActivityManager.MemoryInfo phone = phone();
        long limit = Math.min(phone.totalMem / 4, phone.availMem / 2) >> 20;
        if (reclaim() && !phone.lowMemory) {
            long reserve = Math.max(768L << 20, phone.threshold + (384L << 20));
            long headroom = Math.min(phone.totalMem / 3, phone.availMem - reserve) >> 20;
            limit = Math.max(limit, headroom);
        }
        int best = 1024;
        for (int size : MEMORY) if (size > best && size <= limit) best = size;
        return best;
    }

    /** Whether this leaves the phone so little memory that it may stop Android. */
    boolean tight(int memory) {
        return ((long) memory << 20) > phone().totalMem / 3;
    }

    int memory() {
        return saved.getInt("memory_mb", android16 || alpine ? 1536 : 0);
    }

    void setMemory(int mb) {
        saved.edit().putInt("memory_mb", mb).apply();
    }

    boolean reclaim() {
        return saved.getBoolean("reclaim", true);
    }

    void setReclaim(boolean enabled) {
        saved.edit().putBoolean("reclaim", enabled).apply();
    }

    boolean compressedSwap() {
        return alpine && saved.getBoolean("compressed_swap", false);
    }

    void setCompressedSwap(boolean enabled) {
        saved.edit().putBoolean("compressed_swap", enabled).apply();
    }

    int cores() {
        return saved.getInt("cores", 2);
    }

    void setCores(int count) {
        saved.edit().putInt("cores", count).apply();
    }

    boolean sleepOnContention() {
        return saved.getBoolean("sleep_on_contention", false);
    }

    void setSleepOnContention(boolean sleep) {
        saved.edit().putBoolean("sleep_on_contention", sleep).apply();
    }

    Graphics graphics() {
        if (saved.getBoolean("gpu_graphics", false)) return Graphics.GPU;
        return !android16 && !alpine && saved.getBoolean("compatible_graphics", false)
                ? Graphics.COMPATIBLE : Graphics.FAST;
    }

    boolean sharedGpu() {
        return alpine && graphics() == Graphics.GPU && saved.getBoolean("shared_gpu", false);
    }

    void setGraphics(Graphics choice, boolean shared) {
        saved.edit().putBoolean("gpu_graphics", choice == Graphics.GPU)
                .putBoolean("shared_gpu", shared)
                .putBoolean("compatible_graphics", choice == Graphics.COMPATIBLE).apply();
    }
}
