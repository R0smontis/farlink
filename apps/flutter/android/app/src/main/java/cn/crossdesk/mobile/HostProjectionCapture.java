package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.KeyguardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.Image;
import android.media.ImageReader;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Handler;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.WindowManager;
import java.nio.ByteBuffer;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;

/** All Android capture objects, including their callbacks, belong to the worker looper. */
final class HostProjectionCapture implements DisplayManager.DisplayListener {
    private static final String TAG = "HostProjection";
    private static final int MAX_EDGE = 1920;
    private static final int FRAME_MS = 1000 / 30;

    private final Context context;
    private final Handler worker;
    private final long ticket;
    private final HostProjectionService.Listener listener;
    private final BooleanSupplier stopping;
    private final Consumer<String> stop;
    private final DisplayManager displays;
    private final PowerManager power;
    private final KeyguardManager keyguard;

    private Display display;
    private Context window;
    private MediaProjection projection;
    private VirtualDisplay mirror;
    private ImageReader reader;
    private int contentWidth, contentHeight;
    private int screenWidth, screenHeight, density, rotation;
    private boolean verified;
    private boolean framePending;
    private long nextFrame;

    HostProjectionCapture(Context context, Handler worker, long ticket,
            HostProjectionService.Listener listener, BooleanSupplier stopping, Consumer<String> stop) {
        this.context = context;
        this.worker = worker;
        this.ticket = ticket;
        this.listener = listener;
        this.stopping = stopping;
        this.stop = stop;
        displays = context.getSystemService(DisplayManager.class);
        power = context.getSystemService(PowerManager.class);
        keyguard = context.getSystemService(KeyguardManager.class);
    }

    private final MediaProjection.Callback callback = new MediaProjection.Callback() {
        @Override public void onStop() { stop.accept("projection_stopped"); }

        @Override public void onCapturedContentResize(int width, int height) {
            contentWidth = width;
            contentHeight = height;
            configure();
        }

        @Override public void onCapturedContentVisibilityChanged(boolean visible) {
            if (!visible) stop.accept("capture_hidden");
        }
    };

    void open(Intent grant) {
        if (stopping.getAsBoolean()) return;
        try {
            display = displays.getDisplay(Display.DEFAULT_DISPLAY);
            if (!unlocked()) return;
            if (Build.VERSION.SDK_INT >= 30) {
                window = context.createDisplayContext(display)
                        .createWindowContext(WindowManager.LayoutParams.TYPE_APPLICATION, null);
            }
            projection = context.getSystemService(MediaProjectionManager.class)
                    .getMediaProjection(Activity.RESULT_OK, grant);
            if (projection == null) {
                stop.accept("permission_denied");
                return;
            }
            projection.registerCallback(callback, worker);
            displays.registerDisplayListener(this, worker);
            configure();
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot acquire projection", failure);
            stop.accept("projection_failed");
        }
    }

    private boolean unlocked() {
        if (display != null && display.getState() == Display.STATE_ON && power.isInteractive()
                && !keyguard.isKeyguardLocked() && !keyguard.isDeviceLocked()) return true;
        stop.accept("screen_locked");
        return false;
    }

    @Override public void onDisplayChanged(int id) {
        if (id == Display.DEFAULT_DISPLAY) configure();
    }

    @Override public void onDisplayRemoved(int id) {
        if (id == Display.DEFAULT_DISPLAY) stop.accept("display_removed");
    }

    @Override public void onDisplayAdded(int id) {}

    // Resize and display events can arrive in either order. Never forward a frame
    // during disagreement, including before the first Android 14+ size report.
    private final Runnable checkBounds = this::checkBounds;

    private void checkBounds() {
        configure();
        if (!verified) stop.accept("full_display_required");
    }

    @SuppressWarnings("deprecation")
    void configure() {
        if (stopping.getAsBoolean()) return;
        try {
            if (!unlocked()) return;
            int w, h, dpi;
            if (Build.VERSION.SDK_INT >= 30) {
                Rect bounds = window.getSystemService(WindowManager.class)
                        .getMaximumWindowMetrics().getBounds();
                w = bounds.width();
                h = bounds.height();
                dpi = window.getResources().getConfiguration().densityDpi;
            } else {
                DisplayMetrics metrics = new DisplayMetrics();
                display.getRealMetrics(metrics);
                w = metrics.widthPixels;
                h = metrics.heightPixels;
                dpi = metrics.densityDpi;
            }
            if (w < 2 || h < 2 || dpi <= 0) {
                stop.accept("display_failed");
                return;
            }
            int turn = display.getRotation();
            boolean changed = w != screenWidth || h != screenHeight || dpi != density || turn != rotation;
            boolean matches = Build.VERSION.SDK_INT < 34 || (contentWidth == w && contentHeight == h);
            if (!matches && (verified || mirror == null)) {
                worker.postDelayed(checkBounds, mirror == null ? 5000 : 1000);
            }
            boolean resume = matches && !verified;
            verified = matches;
            if (matches) worker.removeCallbacks(checkBounds);
            if (changed || mirror == null) {
                replaceSurface(w, h, dpi);
                screenWidth = w;
                screenHeight = h;
                density = dpi;
                rotation = turn;
            }
            // A static screen may have queued its only frame before verification.
            if (resume) scheduleFrame(reader);
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot configure projection", failure);
            stop.accept("display_failed");
        }
    }

    static int scaledEdge(int edge, int longest) {
        double scale = Math.min(1.0, (double) MAX_EDGE / longest);
        return Math.max(2, (int) Math.round(edge * scale / 2) * 2);
    }

    private void replaceSurface(int w, int h, int dpi) {
        int longest = Math.max(w, h);
        int width = scaledEdge(w, longest);
        int height = scaledEdge(h, longest);
        ImageReader next = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 3);
        try {
            next.setOnImageAvailableListener(this::scheduleFrame, worker);
            if (mirror == null) {
                mirror = projection.createVirtualDisplay("Farlink", width, height, dpi,
                        DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, next.getSurface(),
                        new VirtualDisplay.Callback() {
                            @Override public void onStopped() { stop.accept("display_stopped"); }
                        }, worker);
                if (mirror == null) throw new IllegalStateException("Missing virtual display");
            } else {
                // A grant is single-use. Rotation must keep the original virtual display.
                mirror.setSurface(null);
                mirror.resize(width, height, dpi);
                mirror.setSurface(next.getSurface());
            }
        } catch (RuntimeException failure) {
            next.close();
            throw failure;
        }
        ImageReader old = reader;
        reader = next;
        if (old != null) old.close();
        nextFrame = 0;
    }

    private final Runnable readFrame = this::readFrame;

    private void scheduleFrame(ImageReader source) {
        if (source != reader || !verified || framePending || stopping.getAsBoolean()) return;
        framePending = true;
        worker.postAtTime(readFrame, Math.max(nextFrame, SystemClock.uptimeMillis()));
    }

    private void readFrame() {
        framePending = false;
        if (!verified || stopping.getAsBoolean()) return;
        try (Image image = reader.acquireLatestImage()) {
            if (image == null || !unlocked()) return;
            if (display.getRotation() != rotation) {
                worker.post(this::configure);
                return;
            }
            int width = image.getWidth(), height = image.getHeight();
            Image.Plane plane = image.getPlanes()[0];
            ByteBuffer rgba = plane.getBuffer();
            int stride = plane.getRowStride();
            if (image.getFormat() != PixelFormat.RGBA_8888 || width != reader.getWidth()
                    || height != reader.getHeight() || plane.getPixelStride() != 4
                    || !validBuffer(rgba, width, height, stride)) {
                stop.accept("invalid_rgba");
                return;
            }
            nextFrame = SystemClock.uptimeMillis() + FRAME_MS;
            if (!stopping.getAsBoolean()) {
                listener.onFrame(ticket, rgba.slice(), width, height, stride);
            }
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot deliver projection frame", failure);
            stop.accept("frame_failed");
        }
    }

    // Android does not guarantee that the last row's trailing padding is mapped.
    static boolean validBuffer(ByteBuffer buffer, int width, int height, int stride) {
        return buffer.isDirect() && width > 0 && height > 0 && stride >= width * 4L
                && buffer.remaining() >= (height - 1L) * stride + width * 4L;
    }

    void close() {
        worker.removeCallbacksAndMessages(null);
        release(() -> displays.unregisterDisplayListener(this));
        if (projection != null) release(() -> projection.unregisterCallback(callback));
        if (mirror != null) release(mirror::release);
        if (reader != null) release(reader::close);
        if (projection != null) release(projection::stop);
    }

    private static void release(Runnable action) {
        try {
            action.run();
        } catch (RuntimeException failure) {
            Log.w(TAG, "Projection cleanup failed", failure);
        }
    }
}
