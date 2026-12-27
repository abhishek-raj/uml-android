package dev.rajab.umlviewer;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.DataInputStream;
import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public final class DisplayActivity extends Activity implements SurfaceHolder.Callback {
    private static final int WIDTH = 480, HEIGHT = 800;
    private final ExecutorService writer = Executors.newSingleThreadExecutor();
    private SurfaceView display;
    private TextView status;
    private volatile Socket connection;
    private boolean live;
    private boolean stopping;
    private int retries;
    private int pointer = -1;

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private Button button(String name, Runnable action) {
        Button button = new Button(this);
        button.setText(name);
        button.setAllCaps(false);
        button.setTextSize(14);
        button.setMinWidth(0);
        button.setOnClickListener(v -> action.run());
        return button;
    }

    @Override public void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null && saved.containsKey("session")) {
            getIntent().putExtra("session", saved.getString("session"));
            getIntent().putExtra("port", saved.getInt("port"));
            getIntent().putExtra("persistent", saved.getBoolean("persistent"));
        }
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.rgb(15, 20, 26));
        root.setOnApplyWindowInsetsListener((v, insets) -> {
            v.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            return insets;
        });
        LinearLayout title = new LinearLayout(this);
        title.setGravity(Gravity.CENTER_VERTICAL);
        status = new TextView(this);
        status.setTextColor(Color.rgb(144, 227, 207));
        status.setPadding(dp(16), 0, 0, 0);
        status.setText("ReDroid 12  /  Connecting");
        status.setOnClickListener(v -> {
            if (connection == null && display.getHolder().getSurface().isValid()) {
                retries = 0;
                connect(display.getHolder());
            }
        });
        title.addView(status, new LinearLayout.LayoutParams(0, -2, 1));
        Button stop = button("Stop", () -> new AlertDialog.Builder(this)
                .setMessage(getIntent().getBooleanExtra("persistent", false)
                        ? "Stop Android? Apps and user data will be kept."
                        : "Stop this disposable guest and discard its changes?")
                .setNegativeButton("Cancel", null)
                .setPositiveButton("Stop", (d, which) -> {
                    if (connection != null) {
                        stopping = true;
                        status.setText("Stopping Android…");
                        send("stop");
                    }
                }).show());
        stop.setTextColor(Color.rgb(255, 170, 156));
        title.addView(stop);
        root.addView(title);
        FrameLayout area = new FrameLayout(this);
        display = new SurfaceView(this);
        display.setContentDescription("ReDroid guest screen");
        // Let the host compositor scale a guest-sized buffer, not the CPU.
        display.getHolder().setFormat(PixelFormat.RGBA_8888);
        display.getHolder().setFixedSize(WIDTH, HEIGHT);
        display.getHolder().addCallback(this);
        display.setOnTouchListener(this::touch);
        area.addView(display, new FrameLayout.LayoutParams(1, 1, Gravity.CENTER));
        area.addOnLayoutChangeListener((v,l,t,r,b,ol,ot,or,ob) -> {
            float scale = Math.min((r-l)/(float) WIDTH, (b-t)/(float) HEIGHT);
            if (scale > 0)
                display.setLayoutParams(new FrameLayout.LayoutParams(
                        Math.round(WIDTH*scale), Math.round(HEIGHT*scale), Gravity.CENTER));
        });
        root.addView(area, new LinearLayout.LayoutParams(-1, 0, 1));
        LinearLayout bar = new LinearLayout(this);
        String[] names = {"Back", "Home", "Recents", "Wake"};
        String[] keys = {"BACK", "HOME", "APP_SWITCH", "WAKEUP"};
        for (int i = 0; i < keys.length; i++) {
            String key = keys[i];
            bar.addView(button(names[i], () -> send(key)), new LinearLayout.LayoutParams(0, dp(54), 1));
        }
        root.addView(bar);
        setContentView(root);
    }

    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        if (getIntent().hasExtra("session")) {
            out.putString("session", getIntent().getStringExtra("session"));
            out.putInt("port", getIntent().getIntExtra("port", 0));
            out.putBoolean("persistent", getIntent().getBooleanExtra("persistent", false));
        }
    }

    @Override protected void onNewIntent(android.content.Intent intent) {
        super.onNewIntent(intent);
        if (intent.hasExtra("session")) {
            setIntent(intent);
            recreate();
        }
    }

    private boolean touch(View v, MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            if (!live) return false;
            pointer = event.getPointerId(0);
        }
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
            send(kind);
            return true;
        }
        int x = Math.max(0, Math.min(WIDTH - 1, (int)(event.getX(index)*WIDTH/v.getWidth())));
        int y = Math.max(0, Math.min(HEIGHT - 1, (int)(event.getY(index)*HEIGHT/v.getHeight())));
        long time = event.getEventTime() - event.getDownTime();
        send(kind + " " + x + " " + y + " " + time);
        return true;
    }

    private void send(String message) {
        Socket socket = connection;
        if (socket == null || writer.isShutdown()) return;
        writer.execute(() -> {
            try {
                if (socket == connection)
                    socket.getOutputStream().write((message + "\n").getBytes(StandardCharsets.US_ASCII));
            } catch (IOException ignored) {
                close(socket);
            }
        });
    }

    private static void close(Socket socket) {
        if (socket == null) return;
        try { socket.close(); } catch (IOException ignored) {}
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        retries = 0;
        connect(holder);
    }

    private void connect(SurfaceHolder holder) {
        if (stopping || connection != null || isDestroyed() || !holder.getSurface().isValid()) return;
        String session = getIntent().getStringExtra("session");
        int port = getIntent().getIntExtra("port", 0);
        if (port < 1024 || port > 65535 || session == null || !session.matches("[0-9a-f]{64}")) {
            status.setText("Launch with boot-android.sh --surface");
            return;
        }
        Socket socket = new Socket();
        status.setText("ReDroid 12  /  Connecting");
        connection = socket;
        display.setKeepScreenOn(true);
        new Thread(() -> render(holder, socket, port, session), "uml-surface").start();
    }

    private void render(SurfaceHolder holder, Socket socket, int port, String session) {
        try {
            socket.connect(new InetSocketAddress("127.0.0.1", port), 3000);
            socket.setTcpNoDelay(true);
            socket.setSoTimeout(5000);
            socket.getOutputStream().write((session + "\n").getBytes(StandardCharsets.US_ASCII));
            DataInputStream in = new DataInputStream(socket.getInputStream());
            if (in.read() != 'S') throw new IOException("Handshake failed");
            socket.setSoTimeout(0);
            ByteBuffer pixels = ByteBuffer.allocate(WIDTH * HEIGHT * 4);
            Bitmap bitmap = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
            bitmap.setHasAlpha(false);
            runOnUiThread(() -> {
                if (connection == socket) status.setText("ReDroid 12  /  Waiting for display");
            });
            boolean first = true;
            while (socket == connection) {
                socket.getOutputStream().write("next\n".getBytes(StandardCharsets.US_ASCII));
                if (in.read() != 'F' || socket != connection) break;
                in.readFully(pixels.array());
                pixels.rewind();
                bitmap.copyPixelsFromBuffer(pixels);
                Canvas canvas = holder.lockCanvas();
                if (canvas == null) break;
                try {
                    canvas.drawBitmap(bitmap, 0, 0, null);
                } finally {
                    holder.unlockCanvasAndPost(canvas);
                }
                if (first) {
                    first = false;
                    Log.i("UmlDisplay", "First frame presented");
                    runOnUiThread(() -> {
                        if (connection != socket) return;
                        retries = 0;
                        live = true;
                        status.setText("ReDroid 12  /  Live");
                    });
                }
            }
        } catch (Exception e) {
            if (connection == socket) Log.e("UmlDisplay", "Display connection failed", e);
        } finally {
            close(socket);
            runOnUiThread(() -> {
                if (connection == socket) {
                    connection = null;
                    live = false;
                    display.setKeepScreenOn(false);
                    if (stopping) {
                        status.setText("Stop requested");
                    } else if (retries < 3) {
                        status.setText("ReDroid 12  /  Reconnecting");
                        display.postDelayed(() -> connect(holder), 500L << retries++);
                    } else {
                        status.setText("Disconnected  /  Tap here to retry");
                    }
                }
            });
        }
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {}
    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        Socket old = connection;
        connection = null;
        live = false;
        close(old);
    }
    @Override protected void onDestroy() {
        writer.shutdownNow();
        super.onDestroy();
    }
}
