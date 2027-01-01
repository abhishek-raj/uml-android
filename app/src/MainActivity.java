package dev.rajab.umlapp;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.Arrays;
import java.util.function.IntConsumer;
import java.util.function.Supplier;

public final class MainActivity extends Activity {
    private static final int INSTALL = 1;
    private Guest guest;
    private Settings settings;
    private TextView status, warning, output;
    private LinearLayout controls;
    private Button resolution, encoder, video, browser, reclaim, trim, swap;
    private TextView address;
    private TextView usage;
    private boolean visible, readingMemory;
    private final Runnable sampleMemory = this::sampleMemory;
    private static final int BACKGROUND = 0xff0d121b, PANEL = 0xff192231,
            INK = 0xfff2f6ff, MUTED = 0xffa7b8ce, ACCENT = 0xff76e2c5, RED = 0xffffa9a5;
    private Button version, main, install, stop, memory, cores, waiting, graphics, reset, check, checkGraphics;
    private final Guest.Listener listener = () -> runOnUiThread(this::refresh);

    static String describe(Guest guest) {
        String name = guest.selected().release.toString();
        switch (guest.state()) {
            case PREPARING: return name + ": " + (guest.detail().isEmpty() ? "Getting ready" : guest.detail());
            case BOOTING: return guest.selected().alpine() && !guest.detail().isEmpty()
                    ? name + ": " + guest.detail() : name + " is starting";
            case RUNNING: return name + " is running";
            case STOPPING: return name + " is saving and stopping";
            default: return name + " is stopped";
        }
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private GradientDrawable rounded(int color, int radius) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(color);
        shape.setCornerRadius(dp(radius));
        return shape;
    }

    private LinearLayout section(LinearLayout root, String title) {
        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setBackground(rounded(PANEL, 20));
        panel.setPadding(dp(8), dp(8), dp(8), dp(8));
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, -2);
        layout.topMargin = dp(16);
        root.addView(panel, layout);
        TextView label = text(panel, 12, MUTED);
        label.setLetterSpacing(0.1f);
        label.setText(title);
        return panel;
    }

    private Button button(LinearLayout parent, String text, View.OnClickListener action) {
        Button button = new Button(this);
        button.setText(text);
        button.setAllCaps(false);
        button.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        button.setTextSize(16);
        button.setPadding(dp(12), dp(10), dp(12), dp(10));
        button.setMinHeight(dp(48));
        button.setStateListAnimator(null);
        style(button, PANEL, INK);
        button.setOnClickListener(action);
        parent.addView(button, new LinearLayout.LayoutParams(-1, -2));
        return button;
    }

    private void style(Button button, int fill, int color) {
        button.setBackground(new RippleDrawable(ColorStateList.valueOf(0x3376e2c5),
                rounded(fill, 13), null));
        button.setTextColor(new ColorStateList(new int[][]{
                {-android.R.attr.state_enabled}, {}}, new int[]{color & 0x66ffffff, color}));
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
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        guest = Guest.get(this);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int side = dp(16);
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft() + side, insets.getSystemWindowInsetTop() + side,
                    insets.getSystemWindowInsetRight() + side, insets.getSystemWindowInsetBottom() + side);
            return insets;
        });
        TextView title = text(root, 28, INK);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setText("UML Android");
        LinearLayout hero = section(root, "VIRTUAL MACHINE");
        status = text(hero, 21, ACCENT);
        usage = text(hero, 14, MUTED);
        version = button(hero, "", v -> chooseVersion());
        style(version, PANEL, MUTED);
        warning = text(hero, 14, 0xffffcf8a);
        main = button(hero, "", v -> primary());
        style(main, ACCENT, BACKGROUND);
        main.setGravity(Gravity.CENTER);
        main.setTypeface(Typeface.DEFAULT_BOLD);
        stop = button(hero, "", v -> guest.stop());
        style(stop, PANEL, RED);
        trim = button(hero, "Trim guest cache", v -> {
            if (guest.trimCache()) {
                trim.setEnabled(false);
                trim.postDelayed(() -> trim.setEnabled(true), 5000);
                android.widget.Toast.makeText(this, "Requested guest cache trim", android.widget.Toast.LENGTH_SHORT).show();
            }
        });
        install = button(hero, "Install an app from this phone…", v -> chooseApp());
        encoder = button(hero, "Check H.264 encoder", v -> run(() -> {
            try {
                return guest.checkEncoder();
            } catch (java.io.IOException | RuntimeException e) {
                return "Video check failed: " + e.getMessage();
            }
        }));
        browser = button(hero, "Start browser viewer with input", v -> startVideo(true));
        video = button(hero, "", v -> startVideo(false));
        address = text(hero, 14, MUTED);
        address.setTextIsSelectable(true);
        controls = new LinearLayout(this);
        controls.setOrientation(LinearLayout.VERTICAL);
        root.addView(controls);
        LinearLayout hardware = section(controls, "RESOURCES");
        memory = button(hardware, "", v -> chooseMemory());
        reclaim = button(hardware, "", v -> choose("Return unused RAM to the phone",
                new String[]{"On: release free blocks and reuse them on demand", "Off: keep allocated memory until shutdown"},
                settings.reclaim() ? 0 : 1, i -> settings.setReclaim(i == 0)));
        swap = button(hardware, "", v -> choose("Compressed swap in Alpine",
                new String[]{"Off", "LZ4: use some guest RAM to compress inactive pages. Costs CPU time."},
                settings.compressedSwap() ? 1 : 0, i -> settings.setCompressedSwap(i == 1)));
        cores = button(hardware, "", v -> chooseCores());
        waiting = button(hardware, "", v -> chooseWaiting());
        graphics = button(hardware, "", v -> chooseGraphics());
        resolution = button(hardware, "", v -> chooseResolution());
        LinearLayout tools = section(controls, "DIAGNOSTICS");
        check = button(tools, "Check this phone", v -> check());
        checkGraphics = button(tools, "Check graphics (experimental)", v -> checkGraphics());
        output = text(root, 12, MUTED);
        output.setTypeface(Typeface.MONOSPACE);
        output.setTextIsSelectable(true);
        output.setVisibility(View.GONE);
        reset = button(root, "", v -> confirmReset());
        style(reset, BACKGROUND, RED);
        // The buttons may not fit in landscape or with large text.
        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(BACKGROUND);
        scroll.addView(root);
        setContentView(scroll);
        if (Build.VERSION.SDK_INT >= 33)
            requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, 0);
    }

    @Override protected void onStart() {
        super.onStart();
        visible = true;
        guest.add(listener);
        refresh();
    }

    @Override protected void onStop() {
        visible = false;
        usage.removeCallbacks(sampleMemory);
        guest.remove(listener);
        super.onStop();
    }

    private void sampleMemory() {
        if (!visible || readingMemory || guest.state() != Guest.State.RUNNING) return;
        readingMemory = true;
        new Thread(() -> {
            String value;
            try {
                value = guest.memoryStatus();
            } catch (java.io.IOException e) {
                value = null;
            }
            String sample = value;
            runOnUiThread(() -> {
                readingMemory = false;
                if (!visible || guest.state() != Guest.State.RUNNING) return;
                usage.setText(sample);
                usage.setVisibility(sample == null ? View.GONE : View.VISIBLE);
                usage.postDelayed(sampleMemory, 3000);
            });
        }, "uml-ram").start();
    }

    private void startVideo(boolean interactive) {
        try {
            if (guest.stream() == null) guest.startStream(interactive);
            else guest.stopStream();
        } catch (java.io.IOException e) {
            log("Cannot start video: " + e.getMessage());
        }
    }

    private void refresh() {
        Image image = guest.selected();
        settings = image.settings;
        String name = image.release.toString();
        Guest.State state = guest.state();
        boolean stopped = state == Guest.State.STOPPED;
        status.setText(describe(guest));
        usage.removeCallbacks(sampleMemory);
        if (state == Guest.State.RUNNING) sampleMemory();
        else usage.setVisibility(View.GONE);
        String text = !guest.error().isEmpty() ? guest.error()
                : !guest.notice().isEmpty() ? guest.notice() : childLimit();
        warning.setText(text);
        warning.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
        version.setText((image.installed() ? "Installed" : "Not installed") + "  ·  Switch system…");
        controls.setVisibility(stopped ? View.VISIBLE : View.GONE);
        version.setVisibility(stopped ? View.VISIBLE : View.GONE);
        main.setText(state == Guest.State.PREPARING ? "Preparing…" : state == Guest.State.STOPPING
                ? "Stopping…" : !stopped ? "Open " + name + " screen"
                : image.installed() ? "Start " + name : "Set up " + name + "…");
        main.setEnabled(stopped || state == Guest.State.RUNNING || state == Guest.State.BOOTING);
        install.setVisibility(state == Guest.State.RUNNING && !image.alpine() ? View.VISIBLE : View.GONE);
        install.setEnabled(!guest.installing());
        boolean canStream = state == Guest.State.RUNNING && settings.sharedGpu();
        VideoStream stream = guest.stream();
        encoder.setVisibility(canStream && stream == null ? View.VISIBLE : View.GONE);
        browser.setVisibility(canStream && stream == null ? View.VISIBLE : View.GONE);
        video.setVisibility(canStream ? View.VISIBLE : View.GONE);
        video.setText(stream == null ? "Start local H.264 stream" : "Stop video stream");
        address.setVisibility(stream == null ? View.GONE : View.VISIBLE);
        address.setText(stream == null ? "" : (stream.interactive() ? "Browser with input" : "Video only")
                + " · This phone or SSH tunnel\n" + stream.url());
        stop.setVisibility(stopped ? View.GONE : View.VISIBLE);
        stop.setText("Stop " + name);
        stop.setEnabled(state != Guest.State.STOPPING);
        trim.setVisibility(state == Guest.State.RUNNING && settings.reclaim() ? View.VISIBLE : View.GONE);
        memory.setText("Memory limit: " + (settings.memory() == 0 ? "Automatic" : size(settings.memory())));
        reclaim.setText("Reclaim unused RAM: " + (settings.reclaim() ? "On" : "Off"));
        swap.setVisibility(image.alpine() ? View.VISIBLE : View.GONE);
        swap.setText("Compressed swap: " + (settings.compressedSwap() ? "LZ4" : "Off"));
        cores.setText("CPU cores: " + settings.cores());
        waiting.setText(settings.sleepOnContention() ? "CPU waiting: Sleep" : "CPU waiting: Standard");
        waiting.setVisibility(settings.cores() > 1 ? View.VISIBLE : View.GONE);
        graphics.setText("Graphics: " + (settings.sharedGpu() ? "Shared GPU buffers" : settings.graphics().label));
        resolution.setVisibility(image.alpine() ? View.VISIBLE : View.GONE);
        resolution.setText("Resolution: " + settings.resolution());
        reset.setText("Reset " + name + "…");
        reset.setVisibility(stopped && image.installed() ? View.VISIBLE : View.GONE);
    }

    private String childLimit() {
        return ProcessLimit.active(this) ? "Your phone limits background processes and may "
                + "stop the guest while it runs. " + ProcessLimit.fix() : "";
    }

    private void start(Image image) {
        if (!ProcessLimit.shouldAsk(this)) {
            GuestService.start(this, image);
            return;
        }
        AlertDialog.Builder dialog = new AlertDialog.Builder(this)
                .setTitle("Your phone may stop Android")
                .setMessage("Your phone allows 32 background processes for all apps together. Android "
                        + "needs more, so parts of it can be stopped at any time, and you could lose "
                        + "unsaved work.\n\n" + ProcessLimit.fix())
                .setNegativeButton("Start anyway", (d, which) -> {
                    ProcessLimit.asked(this);
                    GuestService.start(this, image);
                })
                .setNeutralButton("Copy command", (d, which) -> getSystemService(ClipboardManager.class)
                        .setPrimaryClip(ClipData.newPlainText("adb", ProcessLimit.command())));
        if (ProcessLimit.detectable())
            dialog.setPositiveButton("Developer options", (d, which) -> developerOptions());
        else
            dialog.setPositiveButton("I ran the command", (d, which) -> {
                ProcessLimit.confirmRemoved(this);
                GuestService.start(this, image);
            });
        dialog.show();
    }

    private void developerOptions() {
        try {
            startActivity(new Intent(
                    android.provider.Settings.ACTION_APPLICATION_DEVELOPMENT_SETTINGS));
        } catch (ActivityNotFoundException e) {
            log("In the phone's Settings, open About phone > Software information and tap "
                    + "Build number seven times to turn on Developer options.");
        }
    }

    private void primary() {
        Image image = guest.selected();
        if (guest.state() != Guest.State.STOPPED) {
            startActivity(new Intent(this, ScreenActivity.class));
        } else if (image.installed()) {
            start(image);
        } else {
            Image.Release release = image.release;
            boolean offline = image.supplied() != null;
            String source = offline ? "Imports " + release.archive + " from the app's external folder."
                    + (image.alpine() ? " The first start still downloads the desktop (about "
                    + release.downloadMb + " MiB). Mobile data charges may apply." : "")
                    : "Downloads " + (image.alpine() ? "Alpine Linux, Phosh and Firefox"
                            : "ReDroid from Docker Hub") + " (about " + release.downloadMb
                            + " MiB). Mobile data charges may apply.";
            new AlertDialog.Builder(this)
                    .setTitle("Set up " + release)
                    .setMessage(source + " A fresh setup needs about " + release.neededMb
                            + " MiB free. Each system has its own apps and files."
                            + (release == Image.Release.ANDROID_16
                            ? " Android 16 is experimental. The first boot can take several minutes." : "")
                            + (image.alpine() ? " Alpine is experimental. The first start "
                            + "takes a few minutes. The user's password is 1234." : ""))
                    .setNegativeButton("Cancel", null)
                    .setPositiveButton(offline ? "Import" : "Download",
                            (d, which) -> start(image))
                    .show();
        }
    }

    private void chooseApp() {
        // Bundles such as .apkm and .xapk have no type of their own.
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
        try {
            startActivityForResult(intent, INSTALL);
        } catch (ActivityNotFoundException e) {
            log("This phone has no file picker.");
        }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        if (request == INSTALL && result == RESULT_OK && data != null && data.getData() != null)
            guest.install(data.getData());
    }

    private void chooseVersion() {
        Image.Release[] releases = Image.Release.values();
        String[] names = new String[releases.length];
        for (int i = 0; i < names.length; i++) {
            Image.Release release = releases[i];
            names[i] = release + (release != Image.Release.ANDROID_12 ? " (experimental)" : "")
                    + (guest.forRelease(release).installed() ? " - installed" : " - not installed");
        }
        choose("System", names, guest.selected().release.ordinal(), i -> guest.select(releases[i]));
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
        choose("Memory limit for " + guest.selected().release, names, selected, i -> settings.setMemory(Settings.MEMORY[i]));
    }

    private void chooseCores() {
        String[] names = new String[Settings.CORES.length];
        int selected = 0;
        for (int i = 0; i < names.length; i++) {
            names[i] = String.valueOf(Settings.CORES[i]);
            if (Settings.CORES[i] == settings.cores()) selected = i;
        }
        choose("CPU cores for " + guest.selected().release, names, selected, i -> settings.setCores(Settings.CORES[i]));
    }

    private void chooseWaiting() {
        choose("When threads of one app compete", new String[]{
                "Standard: briefly wait on the CPU",
                "Sleep: may use less CPU, but scrolling can be slower"},
                settings.sleepOnContention() ? 1 : 0, i -> settings.setSleepOnContention(i == 1));
    }

    private void chooseResolution() {
        Settings.Resolution[] modes = Settings.Resolution.values();
        String[] labels = {"Compact", "Portrait", "Landscape", "Tablet (4:3)", "Full HD"};
        for (int i = 0; i < modes.length; ++i) labels[i] += "  ·  " + modes[i];
        choose("Alpine display", labels, settings.resolution().ordinal(), i -> settings.setResolution(modes[i]));
    }

    private void chooseGraphics() {
        String[] names = {
                "GPU (experimental): smoother, but apps may look wrong or crash",
                "Fast: draws on the CPU",
                "Compatible: slower, use it if the screen looks wrong"};
        // Only Android 12 has the Compatible mode, which is last.
        boolean android12 = guest.selected().release == Image.Release.ANDROID_12;
        if (guest.selected().alpine()) {
            names[2] = "Shared GPU buffers (experimental): avoid CPU frame copies";
            choose("Graphics", names, settings.sharedGpu() ? 2 : settings.graphics().ordinal(),
                    i -> settings.setGraphics(i == 2 ? Settings.Graphics.GPU : Settings.Graphics.values()[i], i == 2));
        } else {
            choose("Graphics", android12 ? names : Arrays.copyOf(names, 2), settings.graphics().ordinal(),
                    i -> settings.setGraphics(Settings.Graphics.values()[i], false));
        }
    }

    private void confirmReset() {
        Image image = guest.selected();
        new AlertDialog.Builder(this)
                .setTitle("Reset " + image.release)
                .setMessage("Reset deletes every app, account and file inside " + image.release + ". "
                        + (image.alpine() ? "It downloads everything again at the next start."
                        : "Remove also deletes its system.")
                        + " The other systems and your phone are not affected.")
                .setNeutralButton("Cancel", null)
                .setNegativeButton("Remove", (d, which) -> change(image, true))
                .setPositiveButton("Reset", (d, which) -> change(image, false))
                .show();
    }

    private void change(Image image, boolean remove) {
        if (guest.erase(image, remove)) log((remove ? "Removing " : "Resetting ") + image.release + ".");
    }

    private void check() {
        run(() -> Check.run(getApplicationContext(), this::log)
                ? "This phone can run UML guests." : "UML does not work here yet.");
    }

    private void checkGraphics() {
        run(() -> Check.graphics(getApplicationContext(), this::log)
                ? "This phone's GPU can draw for the guest. To use it, choose Graphics: GPU."
                : "The GPU cannot be used here yet. The guest still works without it.");
    }

    private void run(Supplier<String> test) {
        check.setEnabled(false);
        checkGraphics.setEnabled(false);
        encoder.setEnabled(false);
        output.setText("");
        new Thread(() -> {
            log("\n" + test.get());
            runOnUiThread(() -> {
                check.setEnabled(true);
                checkGraphics.setEnabled(true);
                encoder.setEnabled(true);
            });
        }, "uml-check").start();
    }

    private void log(String line) {
        Log.i("UmlApp", line);
        runOnUiThread(() -> {
            output.setVisibility(View.VISIBLE);
            output.append(line + "\n");
        });
    }
}
