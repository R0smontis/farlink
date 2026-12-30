package cn.crossdesk.mobile;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import java.nio.ByteBuffer;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Consumer;
import org.json.JSONException;
import org.json.JSONObject;

/** One foreground invitation. Owns a new LAN password, borrows the signed-in ID. */
final class HostTransport implements AutoCloseable {
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Context context;
    private final NativeSession signal;
    private final Consumer<JSONObject> listener;
    private final Runnable failed;
    private volatile boolean closed, control;
    private volatile int editor;
    void editor(int id) { editor = id; }
    private long handle, interfacesAt;
    private final AtomicBoolean wakeQueued = new AtomicBoolean();
    private ScheduledFuture<?> poll; // Only touched on NativeSession.RTC.
    private boolean awaitingUi, ended;

    HostTransport(Context context, String name, NativeSession signal, boolean preferHevc,
                  Consumer<JSONObject> listener, Runnable failed) {
        this.context = context;
        this.signal = signal;
        this.listener = listener;
        this.failed = failed;
        NativeSession.RTC.execute(() -> {
            if (closed) return;
            try {
                NativeSession.refreshLocalInterfaces(context);
                String path = context.getNoBackupFilesDir().getAbsolutePath();
                synchronized (this) {
                    handle = nStart(identity(), path, name, BuildConfig.RELEASE_VERSION,
                            preferHevc && HostHevc.available(), android.os.Build.VERSION.SDK_INT >= 33);
                }
                if (handle == 0) { fail(); return; }
                interfacesAt = SystemClock.uptimeMillis() + 5000;
                tick();
            } catch (RuntimeException | LinkageError e) { fail(); }
        });
    }

    private long identity() { return signal == null ? 0 : signal.hostHandle(); }

    void credential(boolean lan, Consumer<String> reply) {
        NativeSession.RTC.execute(() -> {
            String value = closed || handle == 0 ? "" : lan ? nPassword(handle)
                    : signal == null ? "" : signal.hostPassword();
            main.post(() -> reply.accept(closed || value.isEmpty() ? null : value));
        });
    }

    void setControl(boolean allowed) { control = allowed; }

    void configured(long requestId, int fps) {
        NativeSession.RTC.execute(() -> {
            if (!closed && handle != 0) nConfigured(handle, requestId, fps);
        });
    }

    private void fail() { main.post(() -> { if (!closed) failed.run(); }); }

    // Keep one UI delivery in flight. Already approved video may continue
    // on RTC while the UI handles e.g. a batch of gestures or a display change.
    private void tick() {
        poll = null;
        if (closed || ended) return;
        try {
            if (!awaitingUi && SystemClock.uptimeMillis() >= interfacesAt) {
                NativeSession.refreshLocalInterfaces(context);
                interfacesAt = SystemClock.uptimeMillis() + 5000;
            }
            String json = nTick(handle, identity(), control, awaitingUi, editor);
            if (json != null) {
                JSONObject event = new JSONObject(json);
                ended = event.has("end");
                awaitingUi = true;
                main.post(() -> {
                    if (closed) return;
                    listener.accept(event);
                    if (!closed) NativeSession.RTC.execute(() -> {
                        if (closed || ended) return;
                        awaitingUi = false;
                        if (poll != null) poll.cancel(false);
                        tick();
                    });
                });
                if (ended) return;
            }
            // A delayed access unit must drain even if the desktop goes
            // static. Never sleep on the shared RTC thread to pace video.
            poll = NativeSession.RTC.schedule(this::tick, nNextTickUs(handle), TimeUnit.MICROSECONDS);
        } catch (JSONException | RuntimeException | LinkageError e) {
            ended = true;
            fail();
        }
    }

    // Protect the lifetime of the native mailbox across a final capture callback.
    synchronized void frame(ByteBuffer rgba, int w, int h, int stride) {
        if (closed || handle == 0) return;
        if (!nFrame(handle, rgba, w, h, stride)) { fail(); return; }
        wake();
    }

    synchronized int encoded(ByteBuffer data, HostCapturePlan plan, boolean enhanced,
            long pts, int kind, long generation) {
        if (closed || handle == 0) return 0;
        int feedback = nEncoded(handle, data, plan.width, plan.height, plan.fps, enhanced,
                pts, kind, generation);
        if (feedback >= 0 && kind != 2) wake();
        return feedback;
    }

    // No unbounded PCM backlog on the shared signaling/video executor. Never
    // replay old game sounds in a burst after a network stall.
    private final java.util.concurrent.atomic.AtomicInteger audioPending =
            new java.util.concurrent.atomic.AtomicInteger();

    void audio(byte[] data) {
        if (closed || audioPending.get() >= 4) return;
        final long captured = SystemClock.elapsedRealtime();
        final byte[] pcm = data.clone();
        audioPending.incrementAndGet();
        NativeSession.RTC.execute(() -> {
            try {
                if (!closed && !ended && handle != 0 && SystemClock.elapsedRealtime() - captured < 50)
                    nAudio(handle, identity(), pcm);
            } finally { audioPending.decrementAndGet(); }
        });
    }

    private void wake() {
        // A new callback can shorten the pending deadline. The native queue
        // checks it again so early wakes cannot submit two frames together.
        if (wakeQueued.compareAndSet(false, true)) NativeSession.RTC.execute(() -> {
            wakeQueued.set(false);
            if (poll != null && poll.cancel(false)) tick();
        });
    }

    @Override public void close() {
        close(false);
    }

    void announceUpdate() {
        NativeSession.RTC.execute(() -> {
            if (!closed && handle != 0) nAnnounceUpdate(handle, identity());
        });
    }

    void close(boolean localStop) {
        if (closed) return;
        closed = true;
        control = false;
        NativeSession.RTC.execute(() -> {
            long previous;
            synchronized (this) { previous = handle; handle = 0; }
            if (previous == 0) return;
            // Input and capture are already detached. Let the reliable stream
            // drain before tearing down ICE; never sleep on the shared RTC queue.
            if (localStop && nAnnounceStop(previous, identity())) {
                NativeSession.RTC.schedule(() -> nStop(previous, identity()), 180, TimeUnit.MILLISECONDS);
            } else {
                nStop(previous, identity());
            }
        });
    }

    private static native long nStart(long identity, String directory, String name, String version, boolean hevc, boolean text);
    private static native void nAudio(long host, long identity, byte[] pcm);
    private static native String nTick(long host, long identity, boolean control, boolean videoOnly, int editor);
    private static native int nNextTickUs(long host);
    private static native String nPassword(long host);
    private static native boolean nFrame(long host, ByteBuffer rgba, int w, int h, int stride);
    private static native int nEncoded(long host, ByteBuffer data, int width, int height, int fps,
            boolean enhanced, long pts, int kind, long generation);
    private static native void nConfigured(long host, long requestId, int fps);
    private static native void nAnnounceUpdate(long host, long identity);
    private static native boolean nAnnounceStop(long host, long identity);
    private static native void nStop(long host, long identity);
}
