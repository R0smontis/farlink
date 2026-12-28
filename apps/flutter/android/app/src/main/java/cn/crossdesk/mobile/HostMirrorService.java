package cn.crossdesk.mobile;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.hardware.display.VirtualDisplayConfig;
import android.os.Binder;
import android.view.Surface;

/** Runs only in a non-daemon Shizuku v13 user service, never in the app process. */
public final class HostMirrorService extends IHostMirror.Stub {
    private final Context context;
    private final int owner;
    private VirtualDisplay mirror;
    private Context shell;
    private HostTargetInput input;

    public HostMirrorService(Context app) {
        context = app;
        owner = app.getApplicationInfo().uid;
    }

    private void checkCaller() {
        if (Binder.getCallingUid() != owner) throw new SecurityException("Unexpected capture client");
    }

    @Override public synchronized float attach(Surface surface, int width, int height, int dpi, int fps) {
        checkCaller();
        long identity = Binder.clearCallingIdentity();
        try {
            if (surface == null || !surface.isValid() || width < 2 || height < 2
                    || Math.max(width, height) > 3840 || Math.min(width, height) > 2160
                    || dpi <= 0 || fps < 1 || fps > 120) {
                throw new IllegalArgumentException("Invalid mirror");
            }
            // A resolution or FPS change keeps the approved foreground
            // keyboard target but releases any keys that were held down.
            if (input != null) input.cancel();
            if (mirror != null) mirror.release();
            mirror = null;
            // The service runs as the shell UID. Use its actual package for
            // DisplayManager's UID/package attribution check.
            shell = context.createPackageContext("com.android.shell", 0);
            DisplayManager displays = shell.getSystemService(DisplayManager.class);
            VirtualDisplayConfig config = new VirtualDisplayConfig.Builder("Farlink", width, height, dpi)
                    .setFlags(DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR)
                    .setRequestedRefreshRate(fps).setSurface(surface).build();
            mirror = displays.createVirtualDisplay(config);
            if (mirror == null) throw new IllegalStateException("Mirror unavailable");
            return mirror.getDisplay().getRefreshRate();
        } catch (android.content.pm.PackageManager.NameNotFoundException failure) {
            throw new IllegalStateException("Shell unavailable", failure);
        } finally {
            if (surface != null) surface.release();
            Binder.restoreCallingIdentity(identity);
        }
    }

    @Override public synchronized boolean target(String packageName) {
        checkCaller();
        long identity = Binder.clearCallingIdentity();
        try {
            if (mirror == null) return false;
            if (input != null) input.clear();
            if (HostTargetInput.protectedPackage(
                    context.getPackageName(), packageName)) return false;
            if (input == null) input = new HostTargetInput(shell);
            return input.target(shell, owner, packageName);
        } catch (ReflectiveOperationException | RuntimeException unsupported) {
            return false;
        } finally { Binder.restoreCallingIdentity(identity); }
    }

    @Override public synchronized boolean key(int vk, boolean down) {
        checkCaller();
        long identity = Binder.clearCallingIdentity();
        try {
            return input != null && mirror != null && input.key(vk, down, false);
        } finally { Binder.restoreCallingIdentity(identity); }
    }

    private void release() {
        if (input != null) input.clear();
        input = null;
        if (mirror != null) mirror.release();
        mirror = null;
    }

    @Override public synchronized void detach() {
        checkCaller();
        long identity = Binder.clearCallingIdentity();
        try { release(); } finally { Binder.restoreCallingIdentity(identity); }
    }

    @Override public synchronized void destroy() {
        try { release(); } finally { System.exit(0); }
    }
}
