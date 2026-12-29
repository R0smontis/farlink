package cn.crossdesk.mobile;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.projection.MediaProjection;
import android.os.Process;
import android.util.Log;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;

/** API 29+. The only source is a user-granted playback mix. No microphone fallback. */
final class HostPlaybackAudio implements AutoCloseable {
    private static final int RATE = 48000;
    private final BooleanSupplier permitted;
    private final Consumer<byte[]> output;
    private final Runnable failed;
    private volatile boolean closed;
    private AudioRecord active;

    HostPlaybackAudio(MediaProjection projection, BooleanSupplier permitted,
                      Consumer<byte[]> output, Runnable failed) {
        this.permitted = permitted;
        this.output = output;
        this.failed = failed;
        new Thread(() -> capture(projection), "Farlink playback capture").start();
    }

    private void capture(MediaProjection projection) {
        try {
            Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
            var mix = new AudioPlaybackCaptureConfiguration.Builder(projection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                    .addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                    .excludeUid(Process.myUid())
                    .build();
            if (capture(mix, true) || closed) return;
            if (capture(mix, false) || closed) return;
        } catch (RuntimeException unavailable) {
            if (!closed) Log.w("HostAudio", "Playback mix unavailable", unavailable);
        }
        if (!closed) failed.run();
    }

    // MiniRTC downmixes stereo for a mono peer, but a negotiated stereo
    // encoder always needs 480 samples in each channel. Some devices expose
    // playback capture only as mono. Preserve each signed PCM16 sample.
    static void duplicateMono(byte[] mono, byte[] stereo) {
        for (int i = 0; i < mono.length; i += 2) {
            stereo[2 * i] = stereo[2 * i + 2] = mono[i];
            stereo[2 * i + 1] = stereo[2 * i + 3] = mono[i + 1];
        }
    }

    private boolean capture(AudioPlaybackCaptureConfiguration mix, boolean stereo) {
        int channels = stereo ? AudioFormat.CHANNEL_IN_STEREO : AudioFormat.CHANNEL_IN_MONO;
        int min = AudioRecord.getMinBufferSize(RATE, channels, AudioFormat.ENCODING_PCM_16BIT);
        if (min <= 0) return false;
        byte[] frame = new byte[stereo ? 1920 : 960]; // exactly 10 ms
        byte[] packet = stereo ? frame : new byte[1920];
        AudioRecord recorder = null;
        try {
            AudioFormat format = new AudioFormat.Builder().setSampleRate(RATE)
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT).setChannelMask(channels).build();
            recorder = new AudioRecord.Builder().setAudioPlaybackCaptureConfig(mix)
                    .setAudioFormat(format).setBufferSizeInBytes(Math.max(min, frame.length * 4)).build();
            if (recorder.getState() != AudioRecord.STATE_INITIALIZED) return false;
            synchronized (this) {
                if (closed) return true;
                active = recorder;
                recorder.startRecording();
            }
            if (recorder.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) return false;
            int used = 0;
            while (!closed) {
                int count = recorder.read(frame, used, frame.length - used, AudioRecord.READ_BLOCKING);
                if (count <= 0) return closed;
                if (closed || !permitted.getAsBoolean()) {
                    used = 0;
                    continue;
                }
                used += count;
                if (used == frame.length) {
                    if (!stereo) duplicateMono(frame, packet);
                    output.accept(packet);
                    used = 0;
                }
            }
            return true;
        } catch (RuntimeException unavailable) {
            if (!closed) Log.w("HostAudio", "Playback capture unavailable", unavailable);
            return false;
        } finally {
            synchronized (this) {
                active = null;
                if (recorder != null) recorder.release();
            }
        }
    }

    @Override public synchronized void close() {
        closed = true;
        if (active != null) {
            try { active.stop(); } catch (IllegalStateException ignored) {}
        }
    }
}
