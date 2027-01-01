import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.input.InputManager;
import android.media.Image;
import android.media.ImageReader;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.system.Os;
import android.system.OsConstants;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceControl;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.util.concurrent.Semaphore;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;

/** Runs under app_process inside the guest, without an Application object. */
public final class GuestDisplay {
    private static final File ACTIVE = new File("active");
    private static final File EVENT = new File("event");
    private static final File RAW = new File("raw");
    private static final File NEXT = new File("next.frame");
    private static final File JPEG_FRAME = new File("frame.jpg");
    private static final File RAW_FRAME = new File("frame.rgba");
    private static final int WIDTH = 480, HEIGHT = 800;
    private final AtomicLong notifications = new AtomicLong();
    private volatile long acquired, publishedFrames, encodeNs;

    private final Object input;
    private final Method inject;

    private boolean touching;
    private long touchStart;
    private float touchX, touchY;

    private GuestDisplay() throws Exception {
        // Newer InputManager.getInstance() needs ActivityThread.currentApplication().
        Class<?> manager = Build.VERSION.SDK_INT >= 34
                ? Class.forName("android.hardware.input.InputManagerGlobal") : InputManager.class;
        input = manager.getMethod("getInstance").invoke(null);
        inject = manager.getMethod("injectInputEvent", InputEvent.class, int.class);
    }

    private void motion(int action, long start, float x, float y) throws Exception {
        motion(action, start, SystemClock.uptimeMillis(), x, y);
    }

    private void motion(int action, long start, long time, float x, float y) throws Exception {
        MotionEvent event = MotionEvent.obtain(start, time, action, x, y, 0);
        event.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        try {
            inject.invoke(input, event, 0);
        } finally {
            event.recycle();
        }
    }

    private void cancelTouch() throws Exception {
        if (!touching) return;
        touching = false;
        motion(MotionEvent.ACTION_CANCEL, touchStart, touchX, touchY);
    }

    // Fields: down|move|up, x, y, milliseconds since the finger went down.
    private void drag(String[] fields) throws Exception {
        boolean down = "down".equals(fields[0]);
        if (down) {
            cancelTouch();
            touchStart = SystemClock.uptimeMillis();
        } else if (!touching) {
            return;
        }
        touchX = Integer.parseInt(fields[1]);
        touchY = Integer.parseInt(fields[2]);
        touching = !"up".equals(fields[0]);
        // Host timing keeps fling speed right when delivery is uneven.
        long time = Math.min(SystemClock.uptimeMillis(), touchStart + Long.parseLong(fields[3]));
        motion(down ? MotionEvent.ACTION_DOWN : touching ? MotionEvent.ACTION_MOVE
                : MotionEvent.ACTION_UP, touchStart, time, touchX, touchY);
    }

    private void dispatch(String[] fields) throws Exception {
        if ("cancel".equals(fields[0])) {
            cancelTouch();
            return;
        }
        if (fields.length == 4) {
            drag(fields);
            return;
        }
        long start = SystemClock.uptimeMillis();
        if (fields.length == 1) {
            int code = KeyEvent.keyCodeFromString("KEYCODE_" + fields[0]);
            for (int action : new int[]{KeyEvent.ACTION_DOWN, KeyEvent.ACTION_UP}) {
                KeyEvent key = new KeyEvent(start, SystemClock.uptimeMillis(), action, code, 0);
                key.setSource(InputDevice.SOURCE_KEYBOARD);
                inject.invoke(input, key, 0);
            }
            return;
        }
        int x = Integer.parseInt(fields[1]), y = Integer.parseInt(fields[2]);
        boolean swipe = fields.length == 6;
        int endX = swipe ? Integer.parseInt(fields[3]) : x;
        int endY = swipe ? Integer.parseInt(fields[4]) : y;
        int duration = swipe ? Integer.parseInt(fields[5]) : 0;
        motion(MotionEvent.ACTION_DOWN, start, x, y);
        while (SystemClock.uptimeMillis() - start < duration) {
            SystemClock.sleep(16);
            float t = Math.min(1f, (SystemClock.uptimeMillis() - start) / (float) duration);
            motion(MotionEvent.ACTION_MOVE, start, x + t * (endX - x), y + t * (endY - y));
        }
        motion(MotionEvent.ACTION_UP, start, endX, endY);
    }

    private void snapshot(int posted) throws IOException {
        String stats = SystemClock.elapsedRealtimeNanos() + " " + notifications.get()
                + " " + acquired + " " + publishedFrames + " " + encodeNs + " " + posted;
        File tmp = new File("stats.tmp");
        Files.write(tmp.toPath(), stats.getBytes());
        if (!tmp.renameTo(new File("stats"))) throw new IOException("Cannot publish stats");
    }

    // A continuous producer avoids mistaking a static launcher for a slow renderer.
    private void animate(int durationMs) throws IOException {
        SurfaceControl layer = new SurfaceControl.Builder().setName("UML benchmark")
                .setBufferSize(WIDTH, HEIGHT).setFormat(PixelFormat.RGBA_8888).build();
        Surface surface = new Surface(layer);
        try (SurfaceControl.Transaction tx = new SurfaceControl.Transaction()) {
            tx.setLayer(layer, 1000000).setVisibility(layer, true).apply();
            Paint paint = new Paint();
            paint.setColor(0xff4bd2bb);
            int posted = 0;
            long start = SystemClock.elapsedRealtime();
            while (SystemClock.elapsedRealtime() - start < durationMs) {
                Canvas canvas = surface.lockCanvas(null);
                try {
                    canvas.drawColor(0xff20273c);
                    int x = (posted * 13) % WIDTH;
                    canvas.drawRect(x, 0, x + 48, HEIGHT, paint);
                } finally {
                    surface.unlockCanvasAndPost(canvas);
                }
                ++posted;
            }
            snapshot(posted);
            tx.reparent(layer, null).apply();
        } finally {
            surface.release();
            layer.release();
        }
    }

    private static FileInputStream openWake() {
        try {
            return new FileInputStream("/dev/ttyS1");
        } catch (IOException e) {
            System.err.println("uml-display: polling for input: " + e);
            return null;
        }
    }

    private void receiveInput() {
        File device = new File("/dev/uml-input");
        if (device.exists()) {
            byte[] packet = new byte[64];
            try (FileInputStream stream = new FileInputStream(device)) {
                // The app can render during boot, but must not send touches before HOME.
                try (FileOutputStream log = new FileOutputStream("/dev/kmsg")) {
                    log.write("uml-android: viewer connected\n".getBytes());
                }
                for (int n; (n = stream.read(packet)) > 0;) {
                    try {
                        dispatch(new String(packet, 0, n).split(" "));
                    } catch (Exception e) {
                        System.err.println("uml-display: input failed: " + e);
                    }
                }
            } catch (IOException e) {
                throw new IllegalStateException("Input device failed", e);
            }
            return;
        }
        FileInputStream wake = openWake();
        byte[] wakeups = new byte[64];
        while (true) {
            try {
                if (EVENT.isFile()) {
                    String command = new String(Files.readAllBytes(EVENT.toPath())).trim();
                    if (EVENT.delete()) {
                        if ("stats".equals(command)) {
                            snapshot(0);
                        } else if ("animate".equals(command) || "animate-quick".equals(command)) {
                            animate("animate-quick".equals(command) ? 3000 : 15000);
                        } else {
                            dispatch(command.split(" "));
                        }
                    }
                }
            } catch (Exception e) {
                System.err.println("uml-display: input failed: " + e);
            }
            // The host sends a line after publishing each event file.
            try {
                if (wake != null && wake.read(wakeups) > 0) continue;
            } catch (IOException e) {
                System.err.println("uml-display: input wake failed: " + e);
            }
            wake = null;
            SystemClock.sleep(12);
        }
    }

    // Android 12 exposes these platform methods to the guest shell, not the SDK.
    private static IBinder mirror(Surface surface) throws Exception {
        Class<SurfaceControl> sc = SurfaceControl.class;
        IBinder token = (IBinder) sc.getMethod("createDisplay", String.class, boolean.class)
                .invoke(null, "UML viewer", false);
        Rect bounds = new Rect(0, 0, WIDTH, HEIGHT);
        sc.getMethod("openTransaction").invoke(null);
        try {
            sc.getMethod("setDisplaySurface", IBinder.class, Surface.class).invoke(null, token, surface);
            sc.getMethod("setDisplayLayerStack", IBinder.class, int.class).invoke(null, token, 0);
            sc.getMethod("setDisplayProjection", IBinder.class, int.class, Rect.class, Rect.class)
                    .invoke(null, token, 0, bounds, bounds);
        } finally {
            sc.getMethod("closeTransaction").invoke(null);
        }
        return token;
    }

    private void capture(ImageReader reader, Handler handler, FileDescriptor shared) throws Exception {
        // Count callbacks even during compression, but keep only the latest pending frame.
        Semaphore available = new Semaphore(0);
        reader.setOnImageAvailableListener(source -> {
            notifications.incrementAndGet();
            if (available.availablePermits() == 0) available.release();
        }, handler);
        Bitmap bitmap = Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
        Bitmap published = null;
        ByteBuffer packed = null;
        boolean raw = shared != null || RAW.isFile();
        byte[] request = new byte[1];
        long started = SystemClock.uptimeMillis();
        boolean ready = false;
        boolean first = true;
        while (true) {
            // Drain frames already queued before the listener was installed. If the
            // last image is pending, a viewer may reconnect without a new frame.
            if (!first) {
                if (request[0] == 2 && !ready) available.acquire();
                else available.tryAcquire(ready ? 100 : 1000, TimeUnit.MILLISECONDS);
            }
            first = false;
            try (Image image = reader.acquireLatestImage()) {
                if (image != null) {
                    acquired++;
                    Image.Plane plane = image.getPlanes()[0];
                    ByteBuffer pixels = plane.getBuffer();
                    int stride = plane.getRowStride();
                    if (stride != bitmap.getRowBytes()) {
                        if (packed == null) packed = ByteBuffer.allocateDirect(bitmap.getByteCount());
                        packed.clear();
                        for (int y = 0; y < HEIGHT; ++y) {
                            pixels.limit(y * stride + WIDTH * 4).position(y * stride);
                            packed.put(pixels);
                        }
                        packed.flip();
                        pixels = packed;
                    }
                    bitmap.copyPixelsFromBuffer(pixels);
                    ready = published == null || !bitmap.sameAs(published);
                }
            }
            // A format change needs a frame even on an idle screen.
            boolean resend = !ready && published != null && shared == null
                    && ACTIVE.exists() && raw != RAW.isFile();
            boolean requested = (ready || resend) && (shared == null ? ACTIVE.delete()
                    : request[0] == 2 || (Os.read(shared, request, 0, 1) == 1 && request[0] != 0));
            if (requested) {
                long before = System.nanoTime();
                raw = shared != null || RAW.isFile();
                Bitmap source = resend ? published : bitmap;
                if (raw) {
                    if (packed == null) packed = ByteBuffer.allocateDirect(source.getByteCount());
                    packed.clear();
                    source.copyPixelsToBuffer(packed);
                    packed.flip();
                }
                if (shared != null) {
                    if (Os.write(shared, packed) != source.getByteCount())
                        throw new IOException("Incomplete shared frame");
                } else {
                    publishFile(source, raw ? packed : null);
                }
                encodeNs += System.nanoTime() - before;
                publishedFrames++;
                if (resend) continue;
                // Keep the last published pixels for native comparison, reusing both buffers.
                Bitmap previous = published;
                published = bitmap;
                bitmap = previous != null ? previous :
                        Bitmap.createBitmap(WIDTH, HEIGHT, Bitmap.Config.ARGB_8888);
                ready = false;
            }
            if (published == null && !ready && SystemClock.uptimeMillis() - started > 20000)
                throw new IOException("Display mirror did not supply a frame");
        }
    }

    private static void publishFile(Bitmap source, ByteBuffer pixels) throws IOException {
        try (FileOutputStream out = new FileOutputStream(NEXT)) {
            if (pixels != null) {
                while (pixels.hasRemaining()) out.getChannel().write(pixels);
            } else if (!source.compress(Bitmap.CompressFormat.JPEG, 82, out)) {
                throw new IOException("JPEG compression failed");
            }
        }
        if (!NEXT.renameTo(pixels != null ? RAW_FRAME : JPEG_FRAME))
            throw new IOException("Cannot publish frame");
    }

    // Our hwcomposer keeps the device open for as long as it works.
    private static boolean driverSendsFrames() {
        String[] processes = new File("/proc").list((dir, name) -> Character.isDigit(name.charAt(0)));
        if (processes != null) for (String pid : processes) {
            String[] files = new File("/proc/" + pid + "/fd").list();
            if (files != null) for (String fd : files) try {
                if ("/dev/uml-display".equals(Os.readlink("/proc/" + pid + "/fd/" + fd))) return true;
            } catch (android.system.ErrnoException e) {
                // It was closed meanwhile.
            }
        }
        return false;
    }

    public static void main(String[] args) throws Exception {
        Looper.prepareMainLooper();
        GuestDisplay display = new GuestDisplay();
        boolean direct = args.length > 0 && "2".equals(args[0]);
        if (direct && driverSendsFrames()) {
            System.err.println("uml-display: direct input ready");
            display.receiveInput();
            return;
        }
        if (Build.VERSION.SDK_INT >= 36)
            throw new IOException("Android 16 requires the UML display driver");
        if (direct) System.err.println("uml-display: display driver inactive, mirroring instead");
        FileDescriptor shared = direct || args.length > 0 && "1".equals(args[0])
                ? Os.open("/dev/uml-display", OsConstants.O_RDWR | OsConstants.O_CLOEXEC, 0) : null;
        Thread input = new Thread(display::receiveInput, "uml-input");
        input.setDaemon(true);
        input.start();
        HandlerThread callbacks = new HandlerThread("uml-frames");
        callbacks.start();
        try (ImageReader reader = ImageReader.newInstance(WIDTH, HEIGHT, PixelFormat.RGBA_8888, 3)) {
            IBinder token = mirror(reader.getSurface());
            try {
                System.err.println("uml-display: mirror ready");
                display.capture(reader, new Handler(callbacks.getLooper()), shared);
            } finally {
                SurfaceControl.class.getMethod("destroyDisplay", IBinder.class).invoke(null, token);
            }
        } finally {
            callbacks.quitSafely();
            if (shared != null) Os.close(shared);
        }
    }
}
