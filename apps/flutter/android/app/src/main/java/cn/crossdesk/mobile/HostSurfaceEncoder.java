package cn.crossdesk.mobile;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.SystemClock;
import android.util.Log;
import android.view.Surface;
import java.io.IOException;
import java.nio.ByteBuffer;

/** Producer and callbacks run on the capture worker. No RGBA mapping or YUV conversion. */
final class HostSurfaceEncoder extends MediaCodec.Callback implements AutoCloseable {
    interface Sink {
        // CSD and access units are borrowed only for the duration of this call.
        int output(HostSurfaceEncoder source, ByteBuffer data, long capturedUs, int kind);
        void failed(HostSurfaceEncoder source);
    }

    static final int CONFIG = 2, SYNC = 1, DELTA = 0;
    private static final int REQUEST_IDR = 1 << 30;
    private static final String TAG = "HostSurface";
    final HostCapturePlan plan;
    final long generation;
    final boolean mirrorPaced, onDemand;
    final String name;
    final HostCapturePlan.MirrorRate mirrorRate = new HostCapturePlan.MirrorRate();
    final Surface input;
    private final Handler worker;
    private final Sink sink;
    private final MediaCodec codec;
    private final Runnable timeout = this::fail;
    private boolean closed, failed;
    private int bitrate;
    private long nextBitrate;
    private final HostCapturePlan.SyncRequests syncRequests = new HostCapturePlan.SyncRequests();

    static HostSurfaceEncoder open(Handler worker, HostCapturePlan plan, String name,
            long generation, boolean pacedMirror, boolean hevc, boolean onDemand, Sink sink) throws IOException {
        // Some codecs reject an infinite GOP, low latency, or explicit color
        // aspects. Retry each option once without changing the pixel tier.
        for (int options = onDemand ? 3 : 2; ; --options) {
            try {
                return new HostSurfaceEncoder(worker, plan, name, generation, pacedMirror, hevc, sink, options);
            } catch (IllegalArgumentException | MediaCodec.CodecException unsupported) {
                if (options == 0) throw unsupported;
            }
        }
    }

    private HostSurfaceEncoder(Handler worker, HostCapturePlan plan, String name, long generation,
            boolean pacedMirror, boolean hevc, Sink sink, int options) throws IOException {
        this.name = name;
        this.plan = plan;
        this.generation = generation;
        this.mirrorPaced = pacedMirror;
        this.onDemand = options >= 3;
        this.worker = worker;
        this.sink = sink;
        MediaFormat format = MediaFormat.createVideoFormat(hevc ? MediaFormat.MIMETYPE_VIDEO_HEVC
                : MediaFormat.MIMETYPE_VIDEO_AVC, plan.width, plan.height);
        format.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        format.setInteger(MediaFormat.KEY_PROFILE, hevc ? MediaCodecInfo.CodecProfileLevel.HEVCProfileMain
                : MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline);
        // FlutterExternalTexture on macOS samples NV12 as BT.601. Request
        // the same RGB conversion and VUI as the libyuv ABGRToNV12 fallback;
        // leaving this unspecified defaults to 709 on high-resolution XRING.
        if (options >= 1) {
            format.setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT601_NTSC);
            format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED);
            format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO);
        }
        format.setInteger(MediaFormat.KEY_FRAME_RATE, plan.fps);
        format.setInteger(MediaFormat.KEY_OPERATING_RATE, plan.fps);
        format.setInteger(MediaFormat.KEY_PRIORITY, 0);
        if (options >= 2) format.setInteger(MediaFormat.KEY_LATENCY, 1);
        // This is a single live viewer. A large periodic IDR can block its
        // own dependants and force a series of recovery IDRs. Send one on
        // startup, then refresh on receiver demand or a broken local chain.
        format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, onDemand ? -1 : 10);
        // Repeat only for a static desktop so a new FIR or rate update has an output callback.
        format.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 250_000L);
        if (Build.VERSION.SDK_INT >= 29) {
            // The enhanced display already has the exact target refresh rate.
            // Two independent clocks at 120 Hz can discard valid frames on jitter.
            if (!pacedMirror) format.setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, plan.fps);
            format.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
        }
        bitrate = (int) Math.max(2_000_000L, Math.min(12_000_000L,
                (long) plan.width * plan.height * plan.fps / 10));
        format.setInteger(MediaFormat.KEY_BIT_RATE, bitrate);
        codec = MediaCodec.createByCodecName(name);
        Surface surface = null;
        try {
            codec.setCallback(this, worker);
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            input = surface = codec.createInputSurface();
            codec.start();
            worker.postDelayed(timeout, 3000);
        } catch (RuntimeException failure) {
            closed = true;
            if (surface != null) surface.release();
            codec.release();
            throw failure;
        }
    }

    @Override public void onInputBufferAvailable(MediaCodec codec, int index) {}

    private static int aspect(MediaFormat format, String key) {
        return format.containsKey(key) ? format.getInteger(key) : 0;
    }

    @Override public void onOutputFormatChanged(MediaCodec codec, MediaFormat format) {
        if (closed || failed) return;
        try {
            Log.i(TAG, "Encoder " + name + " " + plan.width + "x" + plan.height + "@" + plan.fps
                    + " onDemand=" + onDemand + " mirrorPaced=" + mirrorPaced
                    + " standard/range/transfer=" + aspect(format, MediaFormat.KEY_COLOR_STANDARD)
                    + "/" + aspect(format, MediaFormat.KEY_COLOR_RANGE)
                    + "/" + aspect(format, MediaFormat.KEY_COLOR_TRANSFER));
            for (String key : new String[]{"csd-0", "csd-1", "csd-2"}) {
                ByteBuffer data = format.getByteBuffer(key);
                if (data == null || !data.hasRemaining()) continue;
                if (!data.isDirect()) {
                    ByteBuffer direct = ByteBuffer.allocateDirect(data.remaining());
                    direct.put(data.duplicate()).flip();
                    data = direct;
                }
                if (sink.output(this, data.slice(), 0, CONFIG) < 0) { fail(); return; }
            }
        } catch (RuntimeException failure) { fail(); }
    }

    @Override public void onOutputBufferAvailable(MediaCodec codec, int index, MediaCodec.BufferInfo info) {
        if (closed) return;
        try {
            if (failed || info.size == 0) return;
            if ((info.flags & (MediaCodec.BUFFER_FLAG_PARTIAL_FRAME | MediaCodec.BUFFER_FLAG_END_OF_STREAM)) != 0) {
                fail();
                return;
            }
            ByteBuffer buffer = codec.getOutputBuffer(index);
            if (buffer == null || !buffer.isDirect()) { fail(); return; }
            buffer.position(info.offset).limit(info.offset + info.size);
            int kind = (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0 ? CONFIG
                    : (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0 ? SYNC : DELTA;
            long now = System.nanoTime() / 1000L;
            long pts = info.presentationTimeUs;
            // Some vendors rebase MediaCodec timestamps at zero or use BOOTTIME.
            if (pts <= 0 || pts > now || now - pts > 2_000_000L) pts = now;
            int feedback = sink.output(this, buffer.slice(), pts, kind);
            if (feedback < 0) { fail(); return; }
            if (kind != CONFIG) {
                worker.removeCallbacks(timeout);
                apply(feedback, kind == SYNC);
            }
        } catch (RuntimeException failure) {
            Log.w(TAG, "Surface encoder output failed", failure);
            fail();
        } finally {
            try { codec.releaseOutputBuffer(index, false); }
            catch (IllegalStateException unavailable) { fail(); }
        }
    }

    void requestSync() { apply(REQUEST_IDR, false); }

    private void apply(int feedback, boolean receivedSync) {
        long now = SystemClock.uptimeMillis();
        int target = feedback & ~REQUEST_IDR;
        boolean sync = syncRequests.take(now, (feedback & REQUEST_IDR) != 0, receivedSync);
        if (onDemand && syncRequests.timedOut(now)) {
            Log.w(TAG, "Codec ignored refresh request, retrying with periodic keyframes");
            fail();
            return;
        }
        boolean rate = target > 0 && now >= nextBitrate && Math.abs(target - bitrate) >= bitrate / 20;
        if (!sync && !rate) return;
        Bundle params = new Bundle();
        if (sync) params.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
        if (rate) params.putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, target);
        try {
            codec.setParameters(params);
            if (rate) { nextBitrate = now + 150; bitrate = target; }
        } catch (RuntimeException unsupported) { fail(); }
    }

    @Override public void onError(MediaCodec codec, MediaCodec.CodecException error) {
        Log.w(TAG, "Surface codec failed", error);
        fail();
    }

    private void fail() {
        if (closed || failed) return;
        failed = true;
        // Release the borrowed output buffer before switching to another encoder.
        worker.post(() -> { if (!closed) sink.failed(this); });
    }

    @Override public void close() {
        if (closed) return;
        closed = true;
        worker.removeCallbacks(timeout);
        try { codec.release(); } finally { input.release(); }
    }
}
