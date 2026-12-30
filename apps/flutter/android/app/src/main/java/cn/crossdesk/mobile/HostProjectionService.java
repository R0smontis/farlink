package cn.crossdesk.mobile;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ServiceInfo;
import android.content.res.Configuration;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;
import java.nio.ByteBuffer;
import java.util.UUID;
import java.util.concurrent.atomic.AtomicReference;

/** One foreground service per fresh, user-approved default-display grant. */
public final class HostProjectionService extends Service {
    interface Listener {
        /** Capture thread. Borrowed direct RGBA, valid only until this call returns. */
        void onFrame(long ticket, ByteBuffer rgba, int width, int height, int rowStride);
        int onEncoded(long ticket, ByteBuffer data, HostCapturePlan plan, boolean enhanced,
                long pts, int kind, long generation);
        void onConfigured(long ticket, long requestId, int fps);
        void onAudio(byte[] pcm);
        void onAudioFailed();

        /** Main thread, after the last frame has returned and capture has been released. */
        void onStopped(long ticket, String reason);
    }

    private static final String TAG = "HostProjection";
    private static final String CHANNEL = "farlink_host_projection";
    private static final int NOTIFICATION = 0x464c;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final AtomicReference<Request> ACTIVE = new AtomicReference<>();

    // Neither the grant nor the listener can be restored from a service intent.
    private static final class Request {
        final long ticket;
        final Listener listener;
        final String id = UUID.randomUUID().toString();
        final AtomicReference<String> reason = new AtomicReference<>();
        final Runnable timeout = () -> stop("service_timeout");
        final boolean enhanced, hevc, audio;
        Intent grant;
        HostProjectionService owner; // Main thread only.

        Request(long ticket, Listener listener, Intent grant, boolean enhanced, boolean hevc, boolean audio) {
            this.ticket = ticket;
            this.listener = listener;
            this.grant = grant;
            this.enhanced = enhanced;
            this.hevc = hevc;
            this.audio = audio;
        }

        void stop(String why) {
            if (!reason.compareAndSet(null, why)) return;
            MAIN.post(() -> {
                if (owner == null) complete();
                else owner.shutdown();
            });
        }

        void complete() {
            MAIN.removeCallbacks(timeout);
            grant = null;
            owner = null;
            if (ACTIVE.compareAndSet(this, null)) listener.onStopped(ticket, reason.get());
        }
    }

    // API 34+: the Activity must request createConfigForDefaultDisplay() each time.
    static void start(Context context, Intent data, long ticket, Listener listener,
                      boolean enhanced, boolean hevc, boolean audio) {
        if ((!enhanced || audio) && data == null) {
            MAIN.post(() -> listener.onStopped(ticket, "permission_denied"));
            return;
        }
        if (enhanced && !HostEnhancement.authorized()) {
            MAIN.post(() -> listener.onStopped(ticket, "enhancement_unavailable"));
            return;
        }
        launch(context, new Request(ticket, listener, data == null ? null : new Intent(data),
                enhanced, hevc, audio));
    }

    private static void launch(Context context, Request next) {
        if (!ACTIVE.compareAndSet(null, next)) {
            MAIN.post(() -> next.listener.onStopped(next.ticket, "projection_busy"));
            return;
        }
        MAIN.postDelayed(next.timeout, 10000);
        try {
            if (!notificationsEnabled(context)) {
                next.stop("notifications_disabled");
                return;
            }
            if (next.reason.get() != null) return;
            Intent command = new Intent(context, HostProjectionService.class).setAction(next.id);
            if (context.startForegroundService(command) == null) next.stop("service_unavailable");
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot launch projection service", failure);
            next.stop("service_start_failed");
        }
    }

    static void noteInput(long ticket) {
        Request current = ACTIVE.get();
        if (current != null && current.ticket == ticket && current.reason.get() == null
                && current.owner != null && current.owner.capture != null)
            current.owner.capture.noteInput();
    }

    static void settings(long ticket, int quality, int fps, long requestId, int width, int height) {
        Request current = ACTIVE.get();
        if (current == null || current.ticket != ticket || current.reason.get() != null ||
                current.owner == null || quality < 0 || quality > 2
                || fps < 15 || fps > 240 || width < 0 || height < 0 || width > 16384 || height > 16384) return;
        HostProjectionService service = current.owner;
        HostProjectionCapture capture = service.capture;
        if (capture != null) service.worker.post(() -> capture.settings(quality, fps, requestId, width, height));
    }

    // Only called from the main thread after the peer gate granted control.
    static IHostMirror input(long ticket) {
        Request current = ACTIVE.get();
        if (current == null || !current.enhanced || current.ticket != ticket
                || current.reason.get() != null || current.owner == null
                || current.owner.capture == null) return null;
        return current.owner.capture.input();
    }

    static void stop(long ticket) {
        Request current = ACTIVE.get();
        if (current != null && current.ticket == ticket) current.stop("stopped");
    }

    private Request request;
    private HandlerThread thread;
    private Handler worker;
    private HostProjectionCapture capture;
    private boolean registered;
    private boolean foreground;

    private final BroadcastReceiver controls = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            if (request == null) return;
            String action = intent.getAction();
            if (Intent.ACTION_SCREEN_OFF.equals(action)) request.stop("screen_locked");
            else if (request.id.equals(action)) request.stop("notification_stop");
            else if (intent.getBooleanExtra(NotificationManager.EXTRA_BLOCKED_STATE, false)
                    && (NotificationManager.ACTION_APP_BLOCK_STATE_CHANGED.equals(action)
                    || CHANNEL.equals(intent.getStringExtra(NotificationManager.EXTRA_NOTIFICATION_CHANNEL_ID)))) {
                request.stop("notifications_disabled");
            }
        }
    };

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        Request current = ACTIVE.get();
        if (request != null) return START_NOT_STICKY;
        if (current == null || intent == null || !current.id.equals(intent.getAction())
                || current.reason.get() != null || current.owner != null) {
            stopSelfResult(startId);
            return START_NOT_STICKY;
        }

        request = current;
        current.owner = this;
        MAIN.removeCallbacks(current.timeout);
        try {
            if (!showNotification(current.id)) {
                current.stop("notifications_disabled");
                return START_NOT_STICKY;
            }
            thread = new HandlerThread("Farlink projection");
            thread.start();
            worker = new Handler(thread.getLooper());
            capture = new HostProjectionCapture(this, worker, current.ticket, current.hevc, current.listener,
                    () -> current.reason.get() != null, current::stop);
            Intent grant = current.grant;
            current.grant = null;
            worker.post(() -> capture.open(grant, current.enhanced, current.audio));
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot start foreground projection", failure);
            current.stop("foreground_failed");
        }
        return START_NOT_STICKY;
    }

    private static boolean notificationsEnabled(Context context) {
        NotificationManager manager = context.getSystemService(NotificationManager.class);
        NotificationChannel channel = manager.getNotificationChannel(CHANNEL);
        return manager.areNotificationsEnabled()
                && (channel == null || channel.getImportance() != NotificationManager.IMPORTANCE_NONE);
    }

    private boolean showNotification(String stopAction) {
        NotificationManager manager = getSystemService(NotificationManager.class);
        boolean zh = "zh".equals(getResources().getConfiguration().getLocales().get(0).getLanguage());
        manager.createNotificationChannel(new NotificationChannel(CHANNEL,
                zh ? "屏幕共享" : "Screen sharing", NotificationManager.IMPORTANCE_LOW));
        IntentFilter filter = new IntentFilter(stopAction);
        filter.addAction(Intent.ACTION_SCREEN_OFF);
        if (Build.VERSION.SDK_INT >= 28) {
            filter.addAction(NotificationManager.ACTION_APP_BLOCK_STATE_CHANGED);
            filter.addAction(NotificationManager.ACTION_NOTIFICATION_CHANNEL_BLOCK_STATE_CHANGED);
        }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(controls, filter, RECEIVER_NOT_EXPORTED);
        else registerReceiver(controls, filter);
        registered = true;
        if (!notificationsEnabled(this)) return false;

        PendingIntent stop = PendingIntent.getBroadcast(this, 0,
                new Intent(stopAction).setPackage(getPackageName()), PendingIntent.FLAG_IMMUTABLE);
        Notification.Builder builder = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.ic_menu_camera)
                .setContentTitle(request.audio
                        ? (zh ? "Farlink 正在共享屏幕和设备声音" : "Farlink is sharing your screen and device audio")
                        : (zh ? "Farlink 正在共享整个屏幕" : "Farlink is sharing your entire screen"))
                .setContentText(zh ? "对方可以看到屏幕内容，点按停止共享" : "Your screen is visible. Tap to stop sharing.")
                .setOngoing(true).setOnlyAlertOnce(true).setShowWhen(false)
                .setContentIntent(stop).setDeleteIntent(stop)
                .addAction(new Notification.Action.Builder(null, zh ? "停止共享" : "Stop sharing", stop).build());
        if (Build.VERSION.SDK_INT >= 31) {
            builder.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        }
        if (Build.VERSION.SDK_INT >= 29) {
            int type = request.enhanced && Build.VERSION.SDK_INT >= 34
                    ? ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE
                    : ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION;
            if (request.audio) type |= ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION;
            startForeground(NOTIFICATION, builder.build(), type);
        } else {
            startForeground(NOTIFICATION, builder.build());
        }
        foreground = true;
        return true;
    }

    @Override public void onConfigurationChanged(Configuration configuration) {
        super.onConfigurationChanged(configuration);
        // Window metrics can settle after the display rotation event.
        if (request != null && request.reason.get() == null && capture != null) {
            worker.post(capture::configure);
        }
    }

    private void shutdown() {
        if (worker == null) {
            finishStop();
            return;
        }
        // Never close a reader under an in-flight JNI call, even for a reentrant stop().
        worker.postAtFrontOfQueue(() -> {
            try {
                if (capture != null) capture.close();
            } finally {
                thread.quit();
                MAIN.post(this::finishStop);
            }
        });
    }

    private void unregisterControls() {
        if (registered) {
            unregisterReceiver(controls);
            registered = false;
        }
    }

    private void finishStop() {
        Request finished = request;
        request = null;
        unregisterControls();
        if (foreground) stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
        finished.complete();
    }

    @Override public void onDestroy() {
        unregisterControls();
        if (request != null) request.stop("service_destroyed");
        super.onDestroy();
    }
}
