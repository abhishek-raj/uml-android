package dev.rajab.umlapp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.pm.ActivityInfo;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.media.AudioManager;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.Toast;

import java.io.IOException;

/** The guest's screen. Closing it leaves the guest running. */
public final class ScreenActivity extends Activity implements SurfaceHolder.Callback {
    private Guest guest;
    private Settings.Resolution size;
    private Thread renderer;
    private int pointer = -1;
    private boolean keyboardUsed;
    private int mouseButtons;
    private float horizontal, vertical;
    private boolean copying;
    private int pendingCopy = -1;
    private final Guest.Listener listener = () -> runOnUiThread(() -> {
        if (guest.state() == Guest.State.STOPPED) finish();
    });

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        guest = Guest.get(this);
        size = guest.selected().settings.resolution();
        if (size.width > size.height)
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
        setVolumeControlStream(AudioManager.STREAM_MUSIC);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.BLACK);
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            return insets;
        });
        SurfaceView display = new SurfaceView(this);
        display.setContentDescription(guest.selected().release + " screen");
        // Let the phone's compositor scale a guest-sized buffer, not the CPU.
        display.getHolder().setFormat(PixelFormat.RGBA_8888);
        display.getHolder().setFixedSize(size.width, size.height);
        display.getHolder().addCallback(this);
        display.setOnTouchListener(this::touch);
        if (guest.selected().alpine()) {
            display.setOnHoverListener(this::mouse);
            display.setOnGenericMotionListener(this::mouse);
        }
        FrameLayout area = new FrameLayout(this);
        area.addView(display, new FrameLayout.LayoutParams(1, 1, Gravity.CENTER));
        area.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            float scale = Math.min((r - l) / (float) size.width, (b - t) / (float) size.height);
            int width = Math.round(size.width * scale), height = Math.round(size.height * scale);
            FrameLayout.LayoutParams old = (FrameLayout.LayoutParams) display.getLayoutParams();
            if (scale > 0 && (old.width != width || old.height != height))
                display.post(() -> display.setLayoutParams(
                        new FrameLayout.LayoutParams(width, height, Gravity.CENTER)));
        });
        root.addView(area, new LinearLayout.LayoutParams(-1, 0, 1));
        LinearLayout bar = new LinearLayout(this);
        bar.setBackgroundColor(0xff192231);
        String[] names = {"Back", "Home", "Recents", "Wake"};
        String[] keys = {"BACK", "HOME", "APP_SWITCH", "WAKEUP"};
        for (int i = 0; i < keys.length; i++) {
            String key = keys[i];
            Button button = new Button(this);
            boolean clip = guest.selected().alpine() && key.equals("APP_SWITCH");
            button.setText(clip ? "Copy" : guest.selected().alpine() && key.equals("HOME") ? "Apps" : names[i]);
            button.setAllCaps(false);
            button.setTextColor(0xff76e2c5);
            button.setBackgroundResource(android.R.drawable.list_selector_background);
            button.setMinHeight(Math.round(48 * getResources().getDisplayMetrics().density));
            if (clip) button.setOnClickListener(v -> chooseClipboard());
            else button.setOnClickListener(v -> guest.input(key));
            bar.addView(button, new LinearLayout.LayoutParams(0, -2, 1));
        }
        root.addView(bar);
        setContentView(root);
        guest.add(listener);
        // Android can recreate this screen after killing the app and its guest.
        if (guest.state() == Guest.State.STOPPED) finish();
    }

    private void chooseClipboard() {
        if (copying || guest.state() != Guest.State.RUNNING) return;
        new AlertDialog.Builder(this).setTitle("Copy text")
                .setItems(new String[]{"Phone to Alpine", "Alpine to phone"},
                        (d, which) -> pendingCopy = which)
                .setNegativeButton("Cancel", null).show();
    }

    @Override protected void onPause() {
        pendingCopy = -1;
        super.onPause();
    }

    private void copyText(boolean toGuest) {
        ClipboardLink link = guest.clipboard();
        if (link == null || copying || isFinishing()) return;
        ClipboardManager manager = getSystemService(ClipboardManager.class);
        ClipData clip = toGuest ? manager.getPrimaryClip() : null;
        CharSequence text = clip == null || clip.getItemCount() == 0 ? null : clip.getItemAt(0).getText();
        if (toGuest && (text == null || text.length() == 0)) {
            Toast.makeText(this, "Copy some text on the phone first.", Toast.LENGTH_SHORT).show();
            return;
        }
        copying = true;
        new Thread(() -> {
            try {
                String result = link.exchange(toGuest ? text.toString() : null);
                runOnUiThread(() -> {
                    if (guest.clipboard() != link || isDestroyed() || isFinishing() || !hasWindowFocus()) return;
                    if (!toGuest) manager.setPrimaryClip(ClipData.newPlainText("Alpine", result));
                    Toast.makeText(this, toGuest ? "Copied to Alpine" : "Copied to phone", Toast.LENGTH_SHORT).show();
                });
            } catch (IOException e) {
                runOnUiThread(() -> Toast.makeText(this, e.getMessage(), Toast.LENGTH_SHORT).show());
            } finally {
                runOnUiThread(() -> copying = false);
            }
        }, "uml-clipboard").start();
    }

    // Virtual keyboards and Android's input command can omit the scan code.
    private static int scanCode(KeyEvent event) {
        if (event.getScanCode() != 0) return event.getScanCode();
        int key = event.getKeyCode();
        if (key >= KeyEvent.KEYCODE_A && key <= KeyEvent.KEYCODE_Z)
            return LETTERS[key - KeyEvent.KEYCODE_A];
        if (key >= KeyEvent.KEYCODE_1 && key <= KeyEvent.KEYCODE_9)
            return 2 + key - KeyEvent.KEYCODE_1;
        switch (key) {
            case KeyEvent.KEYCODE_0: return 11;
            case KeyEvent.KEYCODE_ENTER: return 28;
            case KeyEvent.KEYCODE_DEL: return 14;
            case KeyEvent.KEYCODE_SPACE: return 57;
            case KeyEvent.KEYCODE_TAB: return 15;
            case KeyEvent.KEYCODE_ESCAPE: return 1;
            case KeyEvent.KEYCODE_SHIFT_LEFT: return 42;
            case KeyEvent.KEYCODE_SHIFT_RIGHT: return 54;
            case KeyEvent.KEYCODE_CTRL_LEFT: return 29;
            case KeyEvent.KEYCODE_CTRL_RIGHT: return 97;
            case KeyEvent.KEYCODE_ALT_LEFT: return 56;
            case KeyEvent.KEYCODE_ALT_RIGHT: return 100;
            case KeyEvent.KEYCODE_DPAD_UP: return 103;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 108;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 105;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 106;
            default: return 0;
        }
    }

    private static final int[] LETTERS = {30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
            49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44};

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        if (guest != null && guest.selected().alpine() && event.isFromSource(InputDevice.SOURCE_KEYBOARD)
                && guest.state() == Guest.State.RUNNING && event.getAction() != KeyEvent.ACTION_MULTIPLE) {
            int code = scanCode(event);
            int key = event.getKeyCode();
            // Physical Android keyboards already report Linux evdev scan codes.
            if (code >= 1 && code <= 127 && key != KeyEvent.KEYCODE_BACK && key != KeyEvent.KEYCODE_HOME
                    && key != KeyEvent.KEYCODE_POWER && key != KeyEvent.KEYCODE_VOLUME_UP
                    && key != KeyEvent.KEYCODE_VOLUME_DOWN && key != KeyEvent.KEYCODE_VOLUME_MUTE) {
                boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
                if (event.getScanCode() == 0 && !KeyEvent.isModifierKey(key)) {
                    // Samsung can send an extra synthetic down after a complete key pair.
                    if (!down && !event.isCanceled()) {
                        guest.input("key " + code + " 1");
                        guest.input("key " + code + " 0");
                    }
                } else if (!down || event.getRepeatCount() == 0) {
                    keyboardUsed = true;
                    guest.input("key " + code + (down ? " 1" : " 0"));
                }
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) releaseInput();
        // Android permits clipboard reads only after the chooser gives focus back.
        if (focused && pendingCopy >= 0) {
            int direction = pendingCopy;
            pendingCopy = -1;
            copyText(direction == 0);
        }
    }

    private void releaseInput() {
        if (pointer != -1 || keyboardUsed || mouseButtons != 0) guest.input("cancel");
        keyboardUsed = false;
        pointer = -1;
        mouseButtons = 0;
        horizontal = vertical = 0;
    }

    private boolean mouse(View v, MotionEvent event) {
        if (!event.isFromSource(InputDevice.SOURCE_MOUSE)) return false;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL) {
            releaseInput();
            return true;
        }
        if (action == MotionEvent.ACTION_HOVER_EXIT) return true;
        int x = Math.max(0, Math.min(size.width - 1, (int) (event.getX() * size.width / v.getWidth())));
        int y = Math.max(0, Math.min(size.height - 1, (int) (event.getY() * size.height / v.getHeight())));
        mouseButtons = event.getButtonState() & (MotionEvent.BUTTON_PRIMARY |
                MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_TERTIARY);
        if (action == MotionEvent.ACTION_DOWN && mouseButtons == 0) mouseButtons = MotionEvent.BUTTON_PRIMARY;
        if (action == MotionEvent.ACTION_UP) mouseButtons = 0;
        guest.input("mouse " + x + " " + y + " " + mouseButtons);
        if (action == MotionEvent.ACTION_SCROLL) {
            horizontal += event.getAxisValue(MotionEvent.AXIS_HSCROLL);
            vertical += event.getAxisValue(MotionEvent.AXIS_VSCROLL);
            int dx = (int)horizontal, dy = (int)vertical;
            if (dx != 0 || dy != 0) {
                guest.input("wheel " + dx + " " + dy);
                horizontal -= dx;
                vertical -= dy;
            }
        }
        return true;
    }

    private boolean touch(View v, MotionEvent event) {
        if (guest.selected().alpine() && event.isFromSource(InputDevice.SOURCE_MOUSE))
            return mouse(v, event);
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) pointer = event.getPointerId(0);
        int index = event.findPointerIndex(pointer);
        if (index < 0) return true;
        String kind;
        if (action == MotionEvent.ACTION_DOWN) kind = "down";
        else if (action == MotionEvent.ACTION_MOVE) kind = "move";
        else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP
                && event.getActionIndex() == index) kind = "up";
        else if (action == MotionEvent.ACTION_CANCEL) kind = "cancel";
        else return true;
        if (kind.equals("up") || kind.equals("cancel")) pointer = -1;
        if (kind.equals("cancel")) {
            guest.input(kind);
            return true;
        }
        int x = Math.max(0, Math.min(size.width - 1, (int) (event.getX(index) * size.width / v.getWidth())));
        int y = Math.max(0, Math.min(size.height - 1, (int) (event.getY(index) * size.height / v.getHeight())));
        guest.input(kind + " " + x + " " + y + " " + (event.getEventTime() - event.getDownTime()));
        return true;
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        Surface surface = holder.getSurface();
        renderer = new Thread(() -> {
            try {
                guest.render(surface);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            } catch (IOException e) {
                Log.e("UmlGuest", "Display stopped", e);
            }
        }, "uml-screen");
        renderer.start();
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        renderer.interrupt();
        guest.wakeRenderer();
        releaseInput();
        // The surface must not be used after this returns.
        boolean interrupted = false;
        while (renderer.isAlive()) try {
            renderer.join();
        } catch (InterruptedException e) {
            interrupted = true;
        }
        if (interrupted) Thread.currentThread().interrupt();
    }

    @Override protected void onDestroy() {
        guest.remove(listener);
        super.onDestroy();
    }
}
