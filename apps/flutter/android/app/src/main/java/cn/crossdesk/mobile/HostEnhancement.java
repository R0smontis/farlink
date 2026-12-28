package cn.crossdesk.mobile;

import android.content.ComponentName;
import android.content.Context;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.RemoteException;
import android.util.Log;
import android.view.Surface;
import java.util.function.Consumer;
import rikka.shizuku.Shizuku;

/** One explicitly requested, non-daemon mirror. No service is bound while merely waiting. */
final class HostEnhancement implements ServiceConnection, AutoCloseable {
    private static final String TAG = "HostEnhancement";
    private final Handler worker;
    private final Runnable ready, failed;
    private final Shizuku.UserServiceArgs args;
    private final Shizuku.OnBinderDeadListener died = this::disconnected;
    private volatile IHostMirror mirror;
    private boolean closed;

    static boolean available() {
        try {
            return Build.VERSION.SDK_INT >= 34 && Shizuku.pingBinder()
                    && Shizuku.getVersion() >= 13 && Shizuku.getUid() == 2000;
        } catch (RuntimeException unavailable) { return false; }
    }

    static boolean authorized() {
        try {
            return available() && Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED;
        } catch (RuntimeException unavailable) { return false; }
    }

    static void request(int request, Consumer<Boolean> result) {
        if (!available()) { result.accept(false); return; }
        if (authorized()) { result.accept(true); return; }
        Handler main = new Handler(Looper.getMainLooper());
        class Grant implements Shizuku.OnRequestPermissionResultListener, Runnable {
            @Override public void onRequestPermissionResult(int code, int granted) {
                if (code != request) return;
                main.removeCallbacks(this);
                Shizuku.removeRequestPermissionResultListener(this);
                result.accept(granted == PackageManager.PERMISSION_GRANTED && authorized());
            }
            @Override public void run() {
                onRequestPermissionResult(request, PackageManager.PERMISSION_DENIED);
            }
        }
        Grant grant = new Grant();
        Shizuku.addRequestPermissionResultListener(grant);
        main.postDelayed(grant, 45000);
        try { Shizuku.requestPermission(request); }
        catch (RuntimeException failure) { grant.run(); }
    }

    HostEnhancement(Context context, Handler worker, Runnable ready, Runnable failed) {
        this.worker = worker;
        this.ready = ready;
        this.failed = failed;
        args = new Shizuku.UserServiceArgs(new ComponentName(context, HostMirrorService.class))
                .daemon(false).processNameSuffix("host_mirror").version(BuildConfig.VERSION_CODE);
    }

    void bind() {
        if (!authorized()) { failed.run(); return; }
        Shizuku.addBinderDeadListener(died);
        worker.postDelayed(failed, 8000);
        try { Shizuku.bindUserService(args, this); }
        catch (RuntimeException unavailable) { failed.run(); }
    }

    @Override public void onServiceConnected(ComponentName name, IBinder binder) {
        worker.post(() -> {
            if (closed) return;
            worker.removeCallbacks(failed);
            if (mirror != null || binder == null || !authorized()) { failed.run(); return; }
            mirror = IHostMirror.Stub.asInterface(binder);
            ready.run();
        });
    }

    private void disconnected() { worker.post(() -> { if (!closed) failed.run(); }); }
    @Override public void onServiceDisconnected(ComponentName name) { disconnected(); }

    IHostMirror input() { return mirror; }

    boolean ready() { return !closed && mirror != null; }

    float attach(Surface surface, int width, int height, int dpi, int fps) {
        if (!ready() || !authorized()) throw new IllegalStateException("Mirror disconnected");
        try {
            return mirror.attach(surface, width, height, dpi, fps);
        } catch (RemoteException unavailable) {
            throw new IllegalStateException("Mirror failed", unavailable);
        }
    }

    @Override public void close() {
        closed = true;
        worker.removeCallbacks(failed);
        Shizuku.removeBinderDeadListener(died);
        try {
            if (mirror != null) mirror.detach();
        } catch (RemoteException | RuntimeException unavailable) {
            Log.w(TAG, "Mirror already stopped");
        }
        mirror = null;
        try { Shizuku.unbindUserService(args, this, true); }
        catch (RuntimeException unavailable) { Log.w(TAG, "User service disconnected"); }
    }
}
