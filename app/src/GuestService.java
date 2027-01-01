package dev.rajab.umlapp;

import android.app.ActivityManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;

/** Keeps the guest running while the app is minimized. */
public final class GuestService extends Service {
    private static final String CHANNEL = "guest", STOP = "stop";
    private static final int ID = 1;
    private PowerManager.WakeLock awake;
    private int latest;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private MemoryPressure pressure = new MemoryPressure();
    private final Runnable pressureCheck = new Runnable() {
        @Override public void run() {
            Guest guest = Guest.get(GuestService.this);
            if (guest.state() != Guest.State.RUNNING || !guest.selected().settings.reclaim()) return;
            ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
            getSystemService(ActivityManager.class).getMemoryInfo(info);
            long now = SystemClock.elapsedRealtime();
            if (pressure.shouldTrim(now, info.availMem, info.threshold, info.lowMemory)
                    && guest.trimCache()) pressure.requested(now);
            handler.postDelayed(this, 10000);
        }
    };
    private final Guest.Listener listener = () -> handler.post(this::update);

    static void start(Context context, Image image) {
        context.startForegroundService(new Intent(context, GuestService.class)
                .putExtra("release", image.release.number));
    }

    @Override public void onCreate() {
        super.onCreate();
        NotificationChannel channel = new NotificationChannel(CHANNEL, "Android guest",
                NotificationManager.IMPORTANCE_LOW);
        getSystemService(NotificationManager.class).createNotificationChannel(channel);
        awake = getSystemService(PowerManager.class)
                .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "umlapp:guest");
        Guest.get(this).add(listener);
    }

    @Override public int onStartCommand(Intent intent, int flags, int id) {
        Guest guest = Guest.get(this);
        int selected = guest.selected().release.number;
        int requested = intent == null ? selected : intent.getIntExtra("release", selected);
        latest = id;
        if (Build.VERSION.SDK_INT >= 34)
            startForeground(ID, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        else
            startForeground(ID, notification());
        if (intent != null && STOP.equals(intent.getAction())) {
            guest.stop();
            if (guest.state() == Guest.State.STOPPED) stopSelf(id);
        } else if (guest.start(requested, () -> getMainExecutor().execute(this::finished))) {
            pressure = new MemoryPressure();
            if (!awake.isHeld()) awake.acquire();
        } else if (guest.state() == Guest.State.STOPPED) {
            stopSelf(id);
        }
        return START_NOT_STICKY;
    }

    /** On the main thread, like onStartCommand(), so a new session cannot slip in between. */
    private void finished() {
        if (Guest.get(this).state() == Guest.State.STOPPED) stopSelf(latest);
    }

    private Notification notification() {
        Guest guest = Guest.get(this);
        VideoStream stream = guest.stream();
        PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, MainActivity.class),
                PendingIntent.FLAG_IMMUTABLE);
        PendingIntent stop = PendingIntent.getService(this, 1,
                new Intent(this, GuestService.class).setAction(STOP), PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_sys_download_done)
                .setContentTitle(MainActivity.describe(guest))
                .setContentText(stream == null ? null : stream.interactive()
                        ? "Browser viewer with touch enabled" : "Local video stream enabled")
                .setContentIntent(open)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .addAction(new Notification.Action.Builder(null, "Stop", stop).build())
                .build();
    }

    private void update() {
        Guest.State state = Guest.get(this).state();
        if (state == Guest.State.RUNNING && !handler.hasCallbacks(pressureCheck))
            handler.post(pressureCheck);
        if (state != Guest.State.STOPPED)
            getSystemService(NotificationManager.class).notify(ID, notification());
    }

    @Override public void onDestroy() {
        Guest.get(this).remove(listener);
        handler.removeCallbacksAndMessages(null);
        if (awake.isHeld()) awake.release();
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent intent) {
        return null;
    }
}
