package dev.rajab.umlapp;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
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

import java.util.Arrays;
import java.util.function.IntConsumer;
import java.util.function.Supplier;

public final class MainActivity extends Activity {
    private static final int INSTALL = 1;
    private Guest guest;
    private Settings settings;
    private TextView status, warning, output;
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
        version = button(root, "", v -> chooseVersion());
        main = button(root, "", v -> primary());
        install = button(root, "Install an app from this phone…", v -> chooseApp());
        stop = button(root, "Stop Android", v -> guest.stop());
        memory = button(root, "", v -> chooseMemory());
        cores = button(root, "", v -> chooseCores());
        waiting = button(root, "", v -> chooseWaiting());
        graphics = button(root, "", v -> chooseGraphics());
        reset = button(root, "Reset Android…", v -> confirmReset());
        check = button(root, "Check this phone", v -> check());
        checkGraphics = button(root, "Check graphics (experimental)", v -> checkGraphics());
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
        Image image = guest.selected();
        settings = image.settings;
        String name = image.release.toString();
        Guest.State state = guest.state();
        boolean stopped = state == Guest.State.STOPPED;
        status.setText(describe(guest));
        String text = !guest.error().isEmpty() ? guest.error()
                : !guest.notice().isEmpty() ? guest.notice() : childLimit();
        warning.setText(text);
        warning.setVisibility(text.isEmpty() ? View.GONE : View.VISIBLE);
        version.setText("System: " + name);
        version.setVisibility(stopped ? View.VISIBLE : View.GONE);
        main.setText(!stopped ? "Open " + name + " screen"
                : image.installed() ? "Start " + name : "Set up " + name + "…");
        main.setEnabled(stopped || state == Guest.State.RUNNING || state == Guest.State.BOOTING);
        install.setVisibility(state == Guest.State.RUNNING && !image.alpine() ? View.VISIBLE : View.GONE);
        install.setEnabled(!guest.installing());
        stop.setVisibility(stopped ? View.GONE : View.VISIBLE);
        stop.setEnabled(state != Guest.State.STOPPING);
        memory.setText("Memory: " + (settings.memory() == 0 ? "Automatic" : size(settings.memory())));
        cores.setText("CPU cores: " + settings.cores());
        waiting.setText(settings.sleepOnContention() ? "CPU waiting: Sleep" : "CPU waiting: Standard");
        waiting.setVisibility(stopped && settings.cores() > 1 ? View.VISIBLE : View.GONE);
        graphics.setText("Graphics: " + settings.graphics().label);
        for (Button option : new Button[]{memory, cores, graphics})
            option.setVisibility(stopped ? View.VISIBLE : View.GONE);
        if (image.alpine()) graphics.setVisibility(View.GONE);
        reset.setText("Reset " + name + "…");
        reset.setVisibility(stopped && image.installed() ? View.VISIBLE : View.GONE);
        check.setVisibility(stopped ? View.VISIBLE : View.GONE);
        checkGraphics.setVisibility(stopped ? View.VISIBLE : View.GONE);
    }

    private String childLimit() {
        return ProcessLimit.active(this) ? "Your phone limits background processes and may "
                + "stop Android while it runs. " + ProcessLimit.fix() : "";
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
                            + (image.alpine() ? " Alpine is experimental and has no sound yet. The first start "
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
        String[] names = {
                "GPU (experimental): smoother, but apps may look wrong or crash",
                "Fast: draws on the CPU",
                "Compatible: slower, use it if the screen looks wrong"};
        // Android 16 has no Compatible mode, which is last.
        boolean android12 = guest.selected().release == Image.Release.ANDROID_12;
        choose("Graphics", android12 ? names : Arrays.copyOf(names, 2), settings.graphics().ordinal(),
                i -> settings.setGraphics(Settings.Graphics.values()[i]));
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
                : "The GPU cannot be used here yet. Android still works without it.");
    }

    private void run(Supplier<String> test) {
        check.setEnabled(false);
        checkGraphics.setEnabled(false);
        output.setText("");
        new Thread(() -> {
            log("\n" + test.get());
            runOnUiThread(() -> {
                check.setEnabled(true);
                checkGraphics.setEnabled(true);
            });
        }, "uml-check").start();
    }

    private void log(String line) {
        Log.i("UmlApp", line);
        runOnUiThread(() -> output.append(line + "\n"));
    }
}
