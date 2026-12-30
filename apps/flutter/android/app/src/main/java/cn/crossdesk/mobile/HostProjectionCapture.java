package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.KeyguardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Build;
import android.os.Handler;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.Surface;
import java.io.IOException;
import android.view.WindowManager;
import java.nio.ByteBuffer;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;

/** All Android capture objects, including their callbacks, belong to the worker looper. */
final class HostProjectionCapture implements DisplayManager.DisplayListener, HostSurfaceEncoder.Sink {
    private static final String TAG = "HostProjection";

    private final Context context;
    private final boolean hevc;
    private final HostCapturePlan.Recovery recovery = new HostCapturePlan.Recovery();
    private volatile long inputAt = -10000;
    void noteInput() { inputAt = SystemClock.elapsedRealtime(); }

    private final HostCapturePlan.Pressure pressure = new HostCapturePlan.Pressure();
    private final java.util.Set<String> failedEncoders = new java.util.HashSet<>();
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
    private HostPlaybackAudio playback;
    private boolean audioRequested;
    private VirtualDisplay mirror;
    private ImageReader reader;
    private volatile HostEnhancement enhancement;
    private HostSurfaceEncoder encoder;
    private long generation;
    private boolean compatibility, needsSync, periodicKeyframes;
    private int maximumFps = 60;
    private float panelHz;
    private final java.util.Set<Integer> cappedMirrorRates = new java.util.HashSet<>();
    private final java.util.Map<String, MediaCodecInfo.VideoCapabilities> surfaces =
            new java.util.LinkedHashMap<>();
    private final java.util.Map<String, MediaCodecInfo.VideoCapabilities> software =
            new java.util.LinkedHashMap<>();
    private int contentWidth, contentHeight;
    private int screenWidth, screenHeight, density, rotation;
    private volatile boolean verified;
    private boolean framePending;
    private long nextFrameUs;
    private int quality = 2, requestedFps = 60, frameRate = 30;
    private int requestedWidth, requestedHeight;
    private boolean profileChanged;
    private final java.util.List<MediaCodecInfo.VideoCapabilities> encoders = new java.util.ArrayList<>();

    HostProjectionCapture(Context context, Handler worker, long ticket, boolean hevc,
            HostProjectionService.Listener listener, BooleanSupplier stopping, Consumer<String> stop) {
        this.context = context;
        this.worker = worker;
        this.ticket = ticket;
        this.hevc = hevc;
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

    IHostMirror input() { return enhancement == null ? null : enhancement.input(); }

    void open(Intent grant, boolean enhanced, boolean audio) {
        if (stopping.getAsBoolean()) return;
        try {
            display = displays.getDisplay(Display.DEFAULT_DISPLAY);
            if (!unlocked()) return;
            findEncoders();
            worker.postDelayed(checkPressure, 2000);
            if (Build.VERSION.SDK_INT >= 30) {
                window = context.createDisplayContext(display)
                        .createWindowContext(WindowManager.LayoutParams.TYPE_APPLICATION, null);
            }
            if (grant != null) {
                projection = context.getSystemService(MediaProjectionManager.class)
                        .getMediaProjection(Activity.RESULT_OK, grant);
                if (projection == null) {
                    stop.accept("permission_denied");
                    return;
                }
                projection.registerCallback(callback, worker);
                audioRequested = audio && Build.VERSION.SDK_INT >= 29;
            }
            if (enhanced) {
                enhancement = new HostEnhancement(context, worker, () -> {
                    if (stopping.getAsBoolean()) return;
                    try {
                        selectRefreshRate();
                        displays.registerDisplayListener(this, worker);
                        configure();
                    } catch (RuntimeException unavailable) {
                        stop.accept("enhancement_unavailable");
                    }
                }, () -> stop.accept("enhancement_unavailable"));
                enhancement.bind();
                return;
            }
            displays.registerDisplayListener(this, worker);
            configure();
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot acquire projection", failure);
            stop.accept("projection_failed");
        }
    }

    // Poll on the capture thread. UI_HIDDEN is a normal part of every
    // connection and must never reduce the selected quality.
    private final Runnable checkPressure = this::checkPressure;

    private void checkPressure() {
        if (stopping.getAsBoolean()) return;
        try {
            ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
            context.getSystemService(ActivityManager.class).getMemoryInfo(memory);
            boolean hot = Build.VERSION.SDK_INT >= 29 &&
                    power.getCurrentThermalStatus() >= PowerManager.THERMAL_STATUS_SEVERE;
            long now = SystemClock.elapsedRealtime();
            if (pressure.sample(memory.lowMemory || hot, now)) {
                Log.w(TAG, "Capture pressure limit=" + pressure.limited()
                        + " lowMemory=" + memory.lowMemory + " thermal=" + hot);
                profileChanged = true;
                configure();
            } else if (verified && encoder != null) {
                switch (recovery.check(now, pressure.limited() || now - inputAt < 5000)) {
                    case SYNC -> encoder.requestSync();
                    case RESTART -> {
                        Log.w(TAG, "Reattaching stalled capture surface");
                        closeSurface();
                        configure();
                    }
                    default -> { }
                }
            }
        } catch (RuntimeException unavailable) {
            Log.w(TAG, "Pressure sample unavailable");
        }
        worker.postDelayed(checkPressure, 2000);
    }

    private void selectRefreshRate() {
        for (Display.Mode mode : display.getSupportedModes()) {
            panelHz = Math.max(panelHz, mode.getRefreshRate());
        }
        maximumFps = panelHz >= 119 ? 120 : panelHz >= 89 ? 90 : 60;
        requestedFps = maximumFps;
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
        if (stopping.getAsBoolean() ||
                (enhancement != null ? !enhancement.ready() : projection == null)) return;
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
            boolean matches = enhancement != null || Build.VERSION.SDK_INT < 34 || (contentWidth == w && contentHeight == h);
            if (!matches && (verified || mirror == null)) {
                worker.postDelayed(checkBounds, mirror == null ? 5000 : 1000);
            }
            boolean resume = matches && !verified;
            verified = matches;
            if (matches) worker.removeCallbacks(checkBounds);
            if (changed || (encoder == null && reader == null) || profileChanged) {
                // Some displays report a lower rate at attachment. Negotiate
                // down before acknowledging, never announce an uncreated mode.
                do {
                    configureEncoder(w, h, dpi, turn);
                } while (frameRate > maximumFps);
                nextFrameUs = 0;
                profileChanged = false;
                screenWidth = w;
                screenHeight = h;
                density = dpi;
                rotation = turn;
            }
            if (verified && audioRequested && !stopping.getAsBoolean()) {
                audioRequested = false;
                playback = new HostPlaybackAudio(projection, () -> verified && !stopping.getAsBoolean(),
                        listener::onAudio, listener::onAudioFailed);
            }
            if (resume && reader != null) scheduleFrame(reader);
            if (resume && encoder != null && needsSync) encoder.requestSync();
        } catch (RuntimeException failure) {
            Log.w(TAG, "Cannot configure projection", failure);
            stop.accept(enhancement != null ? "enhancement_unavailable" : "display_failed");
        }
    }

    private void configureEncoder(int w, int h, int dpi, int turn) {
        // Keep physical display geometry for input and rotation. Only resize
        // the mirror feeding the encoder, before applying hardware limits.
        HostCapturePlan bound = HostCapturePlan.bound(w, h, requestedWidth, requestedHeight);
        w = bound.width;
        h = bound.height;
        int target = Math.min(maximumFps, requestedFps);
        int tier = pressure.limited() ? Math.min(quality, 1) : quality;
        if (pressure.limited()) target = Math.min(target, 60);
        HostCapturePlan plan = compatibility ? null :
                HostCapturePlan.surface(w, h, tier, target, this::supportsSurface);
        // Emulators and software-only devices can also use Surface
        // input, but keep their previous 1080p/30 compatibility budget.
        boolean useSoftware = !compatibility && plan == null && !software.isEmpty();
        if (useSoftware) plan = HostCapturePlan.compatibility(w, h, quality);
        if (plan == null || !useSurface(plan, dpi, turn, useSoftware, w, h, tier, target)) {
            // The negotiated RTP payload cannot change without a fresh offer.
            // Never feed AVC bytes into a running HEVC session.
            if (hevc) {
                stop.accept("hevc_failed");
                frameRate = 30;
                return;
            }
            plan = HostCapturePlan.select(w, h, tier, target, this::canEncode);
            if (reader == null || plan.width != reader.getWidth() || plan.height != reader.getHeight()
                    || dpi != density || turn != rotation || frameRate != plan.fps) {
                useReader(plan, dpi);
            }
        }
        frameRate = encoder == null ? plan.fps : encoder.plan.fps;
    }

    // Check each input format independently. A Surface-only codec cannot
    // establish the safe resolution for the CPU fallback.
    private void findEncoders() {
        if (hevc) {
            surfaces.putAll(HostHevc.encoders());
            return;
        }
        try {
            for (MediaCodecInfo codec : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
                if (!codec.isEncoder()) continue;
                if (Build.VERSION.SDK_INT >= 29 && codec.isAlias()) continue;
                boolean hardware = Build.VERSION.SDK_INT >= 29
                        ? codec.isHardwareAccelerated() && !codec.isSoftwareOnly()
                        : !codec.getName().startsWith("OMX.google.") && !codec.getName().startsWith("c2.android.");
                try {
                    MediaCodecInfo.CodecCapabilities caps = codec.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC);
                    boolean baseline = false, yuv = false, surface = false;
                    for (MediaCodecInfo.CodecProfileLevel p : caps.profileLevels)
                        baseline |= p.profile == MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline;
                    for (int color : caps.colorFormats) {
                        surface |= color == MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface;
                        yuv |= color == MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420Planar ||
                               color == MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar;
                    }
                    if (baseline && surface && caps.getVideoCapabilities() != null)
                        (hardware ? surfaces : software).put(codec.getName(), caps.getVideoCapabilities());
                    if (hardware && baseline && yuv && caps.getVideoCapabilities() != null)
                        encoders.add(caps.getVideoCapabilities());
                } catch (RuntimeException unsupported) { /* Other MIME type or unavailable codec. */ }
            }
        } catch (RuntimeException unavailable) {
            Log.w(TAG, "Cannot query AVC capabilities, using compatibility capture", unavailable);
        }
    }

    private boolean supportsSurface(int w, int h, int fps) {
        for (var codec : surfaces.entrySet()) {
            try {
                if (!failedEncoders.contains(candidate(codec.getKey(), w, h, fps))
                        && codec.getValue().areSizeAndRateSupported(w, h, fps)) return true;
            } catch (RuntimeException ignored) { }
        }
        return false;
    }

    private boolean canEncode(int width, int height, int fps) {
        for (MediaCodecInfo.VideoCapabilities codec : encoders) {
            try {
                if (codec.areSizeAndRateSupported(width, height, fps)) return true;
            } catch (RuntimeException unsupported) { /* Try another codec. */ }
        }
        return false;
    }

    void settings(int nextQuality, int fps, long requestId, int width, int height) {
        if (stopping.getAsBoolean() || (encoder == null && reader == null)) return;
        if (nextQuality != quality || requestedFps != fps ||
                requestedWidth != width || requestedHeight != height) {
            requestedWidth = width;
            requestedHeight = height;
            quality = nextQuality;
            requestedFps = fps;
            profileChanged = true;
            configure();
        }
        if (!stopping.getAsBoolean()) listener.onConfigured(ticket, requestId, frameRate);
    }

    private void attach(Surface surface, HostCapturePlan plan, int dpi) {
        if (enhancement != null) {
            float hz = enhancement.attach(surface, plan.width, plan.height, dpi, plan.fps);
            if (hz > 0 && hz + 1 < plan.fps) {
                maximumFps = hz >= 89 ? 90 : hz >= 59 ? 60 : 30;
            }
        } else if (mirror == null) {
            mirror = projection.createVirtualDisplay("Farlink", plan.width, plan.height, dpi,
                    DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, surface,
                    new VirtualDisplay.Callback() {
                        @Override public void onStopped() { stop.accept("display_stopped"); }
                    }, worker);
            if (mirror == null) throw new IllegalStateException("Missing virtual display");
        } else {
            // One MediaProjection token can create exactly one virtual display.
            mirror.resize(plan.width, plan.height, dpi);
            mirror.setSurface(surface);
        }
    }

    private static String candidate(String name, int w, int h, int fps) {
        return name + ":" + w + "x" + h + "@" + fps;
    }

    private boolean useSurface(HostCapturePlan plan, int dpi, int turn, boolean useSoftware,
                               int w, int h, int tier, int target) {
        // Never retry the same encoder and geometry in a loop if the vendor
        // reports changing capabilities during a reconfiguration.
        for (int attempt = 0; plan != null && attempt < 12; attempt++) {
            if (trySurface(plan, dpi, turn, useSoftware)) return true;
            if (!hevc) break;
            plan = HostCapturePlan.surface(w, h, tier, target, this::supportsSurface);
        }
        compatibility = true;
        return false;
    }

    private boolean trySurface(HostCapturePlan plan, int dpi, int turn, boolean useSoftware) {
        boolean mirrorPaced = enhancement != null
                && !cappedMirrorRates.contains(plan.fps)
                && plan.mirrorPaces(panelHz, display.getMode().getRefreshRate());
        if (encoder != null && plan.width == encoder.plan.width && plan.height == encoder.plan.height
                && plan.fps == encoder.plan.fps && dpi == density && turn == rotation
                && (!encoder.mirrorPaced || mirrorPaced)) return true;
        // A device may support just one 4K encoder at a time.
        closeSurface();
        for (var codec : (useSoftware ? software : surfaces).entrySet()) {
            HostSurfaceEncoder next;
            String key = candidate(codec.getKey(), plan.width, plan.height, plan.fps);
            if (failedEncoders.contains(key)) continue;
            try {
                if (!codec.getValue().areSizeAndRateSupported(plan.width, plan.height, plan.fps)) continue;
                next = HostSurfaceEncoder.open(worker, plan, codec.getKey(), ++generation,
                        mirrorPaced, hevc, !periodicKeyframes && !useSoftware, this);
            } catch (IOException | RuntimeException unavailable) {
                failedEncoders.add(key);
                Log.w(TAG, "Surface encoder unavailable: " + key, unavailable);
                continue;
            }
            try {
                attach(next.input, plan, dpi);
            } catch (RuntimeException failure) {
                next.close();
                throw failure;
            }
            encoder = next;
            needsSync = true;
            return true;
        }
        return false;
    }

    @Override public int output(HostSurfaceEncoder source, ByteBuffer data, long pts, int kind) {
        if (source != encoder || stopping.getAsBoolean()) return 0;
        if (kind != HostSurfaceEncoder.CONFIG) {
            if (!verified || !unlocked() || display.getRotation() != rotation) {
                needsSync = true;
                return 0;
            }
            recovery.output(SystemClock.elapsedRealtime());
            if (needsSync && kind != HostSurfaceEncoder.SYNC) {
                source.requestSync();
                return 0;
            }
            if (source.mirrorPaced && source.mirrorRate.exceeds(source.plan.fps, pts)
                    && cappedMirrorRates.add(source.plan.fps)) {
                // Reconfigure only after the borrowed codec buffer is
                // returned. A new generation starts with its own IDR.
                worker.post(() -> {
                    if (encoder == source && !stopping.getAsBoolean()) {
                        profileChanged = true;
                        configure();
                    }
                });
            }
            needsSync = false;
        }
        return listener.onEncoded(ticket, data, source.plan, enhancement != null,
                pts, kind, source.generation);
    }

    @Override public void failed(HostSurfaceEncoder source) {
        if (stopping.getAsBoolean() || encoder != source) return;
        if (source.onDemand) {
            // Retry the same hardware and size once with a finite GOP.
            periodicKeyframes = true;
        } else {
            failedEncoders.add(candidate(source.name, source.plan.width, source.plan.height, source.plan.fps));
            compatibility = !hevc;
        }
        closeSurface();
        profileChanged = true;
        configure();
    }

    private void useReader(HostCapturePlan plan, int dpi) {
        closeSurface();
        ImageReader next = ImageReader.newInstance(plan.width, plan.height, PixelFormat.RGBA_8888, 3);
        try {
            next.setOnImageAvailableListener(this::scheduleFrame, worker);
            attach(next.getSurface(), plan, dpi);
            reader = next;
        } catch (RuntimeException failure) {
            next.close();
            throw failure;
        }
    }

    private void closeSurface() {
        worker.removeCallbacks(readFrame);
        framePending = false;
        if (mirror != null) release(() -> mirror.setSurface(null));
        if (encoder != null) release(encoder::close);
        if (reader != null) release(reader::close);
        reader = null;
        encoder = null;
    }

    private final Runnable readFrame = this::readFrame;

    private void scheduleFrame(ImageReader source) {
        if (source != reader || !verified || framePending || stopping.getAsBoolean()) return;
        framePending = true;
        worker.postAtTime(readFrame, Math.max(nextFrameUs / 1000, SystemClock.uptimeMillis()));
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
            nextFrameUs = HostCapturePlan.nextDeadlineUs(nextFrameUs, SystemClock.uptimeMillis(), frameRate);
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
        verified = false;
        if (playback != null) release(playback::close);
        worker.removeCallbacksAndMessages(null);
        release(() -> displays.unregisterDisplayListener(this));
        if (projection != null) release(() -> projection.unregisterCallback(callback));
        if (enhancement != null) release(enhancement::close);
        closeSurface();
        if (mirror != null) release(mirror::release);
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
