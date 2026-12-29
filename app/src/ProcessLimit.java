package dev.rajab.umlapp;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.Build;
import android.provider.Settings;

/**
 * Android 12 and newer allow 32 child processes across all apps and stop the oldest
 * beyond that. A guest needs 50 to 75, and its network helper is always the oldest.
 */
final class ProcessLimit {
    private static final String FLAG = "settings_enable_monitor_phantom_procs";

    private static final String CONFIRMED = "limit_removed", ASKED = "asked";

    private ProcessLimit() {}

    /** Android 12.0 has no switch, and apps cannot read the limit itself. */
    static boolean detectable() {
        return Build.VERSION.SDK_INT != 31;
    }

    static void confirmRemoved(Context context) {
        preferences(context).edit().putBoolean(CONFIRMED, true).apply();
    }

    /** Asks once. Not every phone enforces the limit. */
    static boolean shouldAsk(Context context) {
        return active(context) && !preferences(context).getBoolean(ASKED, false);
    }

    static void asked(Context context) {
        preferences(context).edit().putBoolean(ASKED, true).apply();
    }

    private static SharedPreferences preferences(Context context) {
        return context.getSharedPreferences("process_limit", Context.MODE_PRIVATE);
    }

    /** The same order as Android's FeatureFlagUtils: adb's setting, then the switch. */
    static boolean active(Context context) {
        if (Build.VERSION.SDK_INT < 31) return false;
        if (!detectable()) return !preferences(context).getBoolean(CONFIRMED, false);
        String value = null;
        try {
            value = Settings.Global.getString(context.getContentResolver(), FLAG);
        } catch (SecurityException ignored) {}
        if (value == null || value.isEmpty())
            value = Native.property("persist.sys.fflag.override." + FLAG);
        return value.isEmpty() || Boolean.parseBoolean(value);
    }

    static String fix() {
        if (Build.VERSION.SDK_INT >= 34)
            return "In Developer options, turn on \"Disable child process restrictions\".";
        if (Build.VERSION.SDK_INT >= 32)
            return "In Developer options, open \"Feature flags\" and turn off \"" + FLAG
                    + "\". If your phone doesn't show it, run this command with adb:\n\n" + command();
        return "Run this command with adb:\n\n" + command();
    }

    static String command() {
        if (Build.VERSION.SDK_INT >= 32) return "adb shell settings put global " + FLAG + " false";
        return "adb shell \"device_config set_sync_disabled_for_tests persistent; "
                + "device_config put activity_manager max_phantom_processes 2147483647\"";
    }
}
