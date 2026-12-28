package dev.rajab.umlapp;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.function.IntConsumer;

public final class MainActivity extends Activity {
    private Guest guest;
    private Settings settings;
    private TextView status, warning, output;
    private Button main, stop, memory, cores, waiting, graphics, reset, check;
    private final Guest.Listener listener = () -> runOnUiThread(this::refresh);

    static String describe(Guest guest) {
        switch (guest.state()) {
            case PREPARING: return guest.detail().isEmpty() ? "Getting ready" : guest.detail();
            case BOOTING: return "Android is starting";
            case RUNNING: return "Android is running";
            case STOPPING: return "Android is saving and stopping";
            default: return "Android is stopped";
        }
    }

    private Button button(LinearLayout parent, String text, View.OnClickListener action) {
        Button button = new Button(this);
        button.setText(text);
        button.setAllCaps(false);
        button.setOnClickListener(action);
        parent.addView(button, new LinearLayout.LayoutParams(-1, -2));
        return button;
    }

    private TextView text(LinearLayout parent, int size, int color) {
        TextView view = new TextView(this);
        view.setTextSize(size);
        view.setTextColor(color);
        int pad = Math.round(8 * getResources().getDisplayMetrics().density);
        view.setPadding(pad, pad, pad, pad);
        parent.addView(view);
        return view;
    }

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        guest = Guest.get(this);
        settings = guest.settings;
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.rgb(15, 20, 26));
        int side = Math.round(16 * getResources().getDisplayMetrics().density);
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft() + side, insets.getSystemWindowInsetTop() + side,
                    insets.getSystemWindowInsetRight() + side, insets.getSystemWindowInsetBottom());
            return insets;
        });
        status = text(root, 20, Color.rgb(144, 227, 207));
        warning = text(root, 14, Color.rgb(255, 200, 120));
        main = button(root, "", v -> primary());
        stop = button(root, "Stop Android", v -> guest.stop());
        memory = button(root, "", v -> chooseMemory());
        cores = button(root, "", v -> chooseCores());
        waiting = button(root, "", v -> chooseWaiting());
        graphics = button(root, "", v -> chooseGraphics());
        reset = button(root, "Reset Android…", v -> confirmReset());
        check = button(root, "Check this phone", v -> check());
        output = text(root, 12, Color.rgb(200, 211, 221));
        output.setTypeface(Typeface.MONOSPACE);
        output.setTextIsSelectable(true);
        // The buttons may not fit in landscape or with large text.
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(Color.rgb(15, 20, 26));
        scroll.addView(root);
        setContentView(scroll);
        if (Build.VERSION.SDK_INT >= 33)
            requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, 0);
    }

    @Override protected void onStart() {
        super.onStart();
        guest.add(listener);
        refresh();
    }

    @Override protected void onStop() {
        guest.remove(listener);
        super.onStop();
    }

    private void refresh() {
        Guest.State state = guest.state();
        boolean stopped = state == Guest.State.STOPPED;
        status.setText(describe(guest));
        String text = !guest.error().isEmpty() ? guest.error() : childLimit();
        warning.setText(text);
        warning.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
        main.setText(!stopped ? "Open Android's screen"
                : guest.image.installed() ? "Start Android" : "Set up Android…");
        main.setEnabled(stopped || state == Guest.State.RUNNING || state == Guest.State.BOOTING);
        stop.setVisibility(stopped ? View.GONE : View.VISIBLE);
        stop.setEnabled(state != Guest.State.STOPPING);
        memory.setText("Memory: " + (settings.memory() == 0 ? "Automatic" : size(settings.memory())));
        cores.setText("CPU cores: " + settings.cores());
        waiting.setText(settings.sleepOnContention() ? "CPU waiting: Sleep" : "CPU waiting: Standard");
        waiting.setVisibility(stopped && settings.cores() > 1 ? View.VISIBLE : View.GONE);
        graphics.setText(settings.compatible() ? "Graphics: Compatible" : "Graphics: Fast");
        for (Button option : new Button[]{memory, cores, graphics})
            option.setVisibility(stopped ? View.VISIBLE : View.GONE);
        reset.setVisibility(stopped && guest.image.installed() ? View.VISIBLE : View.GONE);
        check.setVisibility(stopped ? View.VISIBLE : View.GONE);
    }

    /** Android normally allows 32 child processes across all apps. The guest needs about 80. */
    private String childLimit() {
        if (Build.VERSION.SDK_INT < 31) return "";
        try {
            String monitor = android.provider.Settings.Global.getString(getContentResolver(),
                    "settings_enable_monitor_phantom_procs");
            if ("false".equals(monitor)) return "";
            return "Android may kill the guest while it runs. Turn on \"Disable child process "
                    + "restrictions\" in Developer options first.";
        } catch (SecurityException e) {
            return "";
        }
    }

    private void primary() {
        if (guest.state() != Guest.State.STOPPED) {
            startActivity(new Intent(this, ScreenActivity.class));
        } else if (guest.image.installed()) {
            GuestService.start(this);
        } else {
            new AlertDialog.Builder(this)
                    .setTitle("Set up Android")
                    .setMessage("This downloads Android 12 (ReDroid, about " + Image.DOWNLOAD_MB
                            + " MB) from Docker Hub and needs about 2.8 GB of free storage. "
                            + "Mobile data charges may apply.")
                    .setNegativeButton("Cancel", null)
                    .setPositiveButton("Download", (d, which) -> GuestService.start(this))
                    .show();
        }
    }

    private void choose(String title, String[] names, int selected, IntConsumer save) {
        new AlertDialog.Builder(this)
                .setTitle(title)
                .setSingleChoiceItems(names, selected, (d, which) -> {
                    save.accept(which);
                    refresh();
                    d.dismiss();
                })
                .setNegativeButton("Cancel", null)
                .show();
    }

    private static String size(int mb) {
        return mb % 1024 == 0 ? mb / 1024 + " GB" : mb / 1024f + " GB";
    }

    private void chooseMemory() {
        String[] names = new String[Settings.MEMORY.length];
        int selected = 0;
        for (int i = 0; i < names.length; i++) {
            int mb = Settings.MEMORY[i];
            names[i] = mb == 0 ? "Automatic (now " + size(settings.automaticMemory()) + ")"
                    : size(mb) + (settings.tight(mb) ? ": your phone may stop Android" : "");
            if (mb == settings.memory()) selected = i;
        }
        choose("Memory for Android", names, selected, i -> settings.setMemory(Settings.MEMORY[i]));
    }

    private void chooseCores() {
        String[] names = new String[Settings.CORES.length];
        int selected = 0;
        for (int i = 0; i < names.length; i++) {
            names[i] = String.valueOf(Settings.CORES[i]);
            if (Settings.CORES[i] == settings.cores()) selected = i;
        }
        choose("CPU cores for Android", names, selected, i -> settings.setCores(Settings.CORES[i]));
    }

    private void chooseWaiting() {
        choose("When threads of one app compete", new String[]{
                "Standard: briefly wait on the CPU",
                "Sleep: may use less CPU, but scrolling can be slower"},
                settings.sleepOnContention() ? 1 : 0, i -> settings.setSleepOnContention(i == 1));
    }

    private void chooseGraphics() {
        choose("Graphics", new String[]{"Fast", "Compatible: slower, use it if the screen looks wrong"},
                settings.compatible() ? 1 : 0, i -> settings.setCompatible(i == 1));
    }

    private void confirmReset() {
        new AlertDialog.Builder(this)
                .setTitle("Reset Android")
                .setMessage("Reset deletes every app, account and file inside this Android. "
                        + "Remove also deletes the downloaded system. Your phone is not affected.")
                .setNeutralButton("Cancel", null)
                .setNegativeButton("Remove", (d, which) -> change(true))
                .setPositiveButton("Reset", (d, which) -> change(false))
                .show();
    }

    private void change(boolean remove) {
        if (guest.erase(remove)) log(remove ? "Removing Android." : "Resetting Android.");
    }

    private void check() {
        check.setEnabled(false);
        output.setText("");
        new Thread(() -> {
            boolean passed = Check.run(getApplicationContext(), this::log);
            log(passed ? "\nThis phone can run UML guests." : "\nUML does not work here yet.");
            runOnUiThread(() -> check.setEnabled(true));
        }, "uml-check").start();
    }

    private void log(String line) {
        Log.i("UmlApp", line);
        runOnUiThread(() -> output.append(line + "\n"));
    }
}
