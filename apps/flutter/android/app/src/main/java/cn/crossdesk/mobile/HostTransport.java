package cn.crossdesk.mobile;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import java.nio.ByteBuffer;
import java.util.concurrent.TimeUnit;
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
    private long handle, interfacesAt;

    HostTransport(Context context, String name, NativeSession signal,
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
                    handle = nStart(identity(), path, name, BuildConfig.RELEASE_VERSION);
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

    private void fail() { main.post(() -> { if (!closed) failed.run(); }); }

    // Bound the number of pending ticks and UI deliveries to one each.
    private void tick() {
        if (closed) return;
        try {
            if (SystemClock.uptimeMillis() >= interfacesAt) {
                NativeSession.refreshLocalInterfaces(context);
                interfacesAt = SystemClock.uptimeMillis() + 5000;
            }
            String json = nTick(handle, identity(), control);
            if (json == null) {
                NativeSession.RTC.schedule(this::tick, 10, TimeUnit.MILLISECONDS);
            } else {
                JSONObject event = new JSONObject(json);
                main.post(() -> {
                    if (closed) return;
                    listener.accept(event);
                    if (!closed) NativeSession.RTC.execute(this::tick);
                });
            }
        } catch (JSONException | RuntimeException | LinkageError e) { fail(); }
    }

    // Protect the lifetime of the native mailbox across a final capture callback.
    synchronized void frame(ByteBuffer rgba, int w, int h, int stride) {
        if (!closed && handle != 0 && !nFrame(handle, rgba, w, h, stride)) fail();
    }

    @Override public void close() {
        close(false);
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

    private static native long nStart(long identity, String directory, String name, String version);
    private static native String nTick(long host, long identity, boolean control);
    private static native String nPassword(long host);
    private static native boolean nFrame(long host, ByteBuffer rgba, int w, int h, int stride);
    private static native boolean nAnnounceStop(long host, long identity);
    private static native void nStop(long host, long identity);
}
