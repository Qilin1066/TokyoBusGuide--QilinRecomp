package io.github.qilin1066.tokyobus;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.IBinder;
import android.os.PowerManager;

// While the launcher copies a disc or builds a game (minutes), the app runs this foreground service
// with a notification saying what it is doing: an app with one is not ended in the background as an
// idle one is, so the work goes on when the player switches app or the screen turns off. Before it, the
// work ran on a plain thread that Android could end with the app, a build lost halfway.
// Everything here runs on the main thread (LauncherActivity's begin, setProgress and endTask).
public final class WorkService extends Service {
    private static final String CHANNEL = "work";
    private static final int NOTIFICATION = 1;
    private static final String DONE_CHANNEL = "done";
    private static final int DONE = 2;
    private static WorkService running;
    private static boolean wanted;
    private static String text = "";
    // The processor kept awake while the work runs: with the screen off, a foreground service alone
    // doesn't stop the device from sleeping, and the compilers stood still until it woke.
    private PowerManager.WakeLock awake;

    // From a screen the player is using (a foreground service can't be started from the background).
    static void start(Context c, String what) {
        wanted = true;
        text = what;
        if (running != null) { running.show(); return; }
        try {
            c.startForegroundService(new Intent(c, WorkService.class));
        } catch (RuntimeException e) {
            // Refused (the app in the background already): the work goes on without it, as it did before.
            android.util.Log.w("QilinWork", "Cannot start the foreground service", e);
            wanted = false;
        }
    }
    static void progress(String what) {
        text = what;
        if (running != null) running.show();
    }
    static void stop() {
        wanted = false;
        if (running != null) running.end();
        // (Not started yet: onStartCommand ends it at once, after the startForeground Android requires.)
    }

    // The end of the work, for a player who isn't looking at the app: a notification of its own, gone once the app is open.
    static void done(Context c, String title, String what) {
        NotificationManager manager = c.getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(DONE_CHANNEL, Say.it(c, "Finished"), NotificationManager.IMPORTANCE_DEFAULT));
        Intent open = new Intent(c, LauncherActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        manager.notify(DONE, new Notification.Builder(c, DONE_CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download_done)
            .setContentTitle(Say.it(c, title))
            .setContentText(Say.it(c, what))
            .setStyle(new Notification.BigTextStyle().bigText(Say.it(c, what)))
            .setAutoCancel(true)
            .setContentIntent(PendingIntent.getActivity(c, 0, open, PendingIntent.FLAG_IMMUTABLE))
            .build());
    }
    static void seen(Context c) { c.getSystemService(NotificationManager.class).cancel(DONE); }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        running = this;
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, Say.it(this, "Copying and building"), NotificationManager.IMPORTANCE_LOW));
        startForeground(NOTIFICATION, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        if (awake == null) {
            PowerManager power = getSystemService(PowerManager.class);
            if (power != null) {
                awake = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "tokyobus:work");
                awake.setReferenceCounted(false);
                awake.acquire(4 * 60 * 60 * 1000L);  // (a build takes minutes; never held for ever)
            }
        }
        if (!wanted) end();
        return START_NOT_STICKY;
    }
    private Notification notification() {
        Intent open = new Intent(this, LauncherActivity.class).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        return new Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_sys_download)
            .setContentTitle(getString(R.string.app_name))
            .setContentText(Say.it(this, text.isEmpty() ? "Working…" : text))
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE))
            .build();
    }
    private void show() { getSystemService(NotificationManager.class).notify(NOTIFICATION, notification()); }
    private void release() {
        if (awake != null && awake.isHeld()) awake.release();
        awake = null;
    }
    private void end() {
        if (running == this) running = null;
        release();
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }
    // Android 15 limits a data-sync service's time (hours, far past a build): ended when told.
    @Override public void onTimeout(int startId, int type) { end(); }
    @Override public void onDestroy() {
        if (running == this) running = null;
        release();
        super.onDestroy();
    }
    @Override public IBinder onBind(Intent intent) { return null; }
}
