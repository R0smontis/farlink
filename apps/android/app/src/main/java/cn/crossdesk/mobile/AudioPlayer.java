package cn.crossdesk.mobile;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.Build;
import android.os.Process;
import android.os.SystemClock;
import android.util.Log;
import java.util.ArrayDeque;

/** Bounded audio queue: network callbacks never block on the speaker. */
final class AudioPlayer implements AutoCloseable {
    private static final int SAMPLE_RATE = 48000;
    private static final int SAMPLES_PER_FRAME = SAMPLE_RATE / 100;
    private static final int MONO_BYTES = SAMPLES_PER_FRAME * Short.BYTES;
    private static final int STEREO_BYTES = 2 * MONO_BYTES;
    private static final int MAX_QUEUED_FRAMES = 12;
    private final ArrayDeque<byte[]> queue = new ArrayDeque<>(MAX_QUEUED_FRAMES);
    private int queuedFrames;
    private boolean enabled = true;
    private volatile boolean closed;
    private volatile boolean reset;

    AudioPlayer() { new Thread(this::play, "CrossDesk audio").start(); }

    // MiniRTC sends one 10 ms block per decode. A batch of whole stereo
    // blocks is also valid. Never reinterpret a partial block as mono.
    private static int channels(int bytes) {
        if (bytes == MONO_BYTES) return 1;
        return bytes > 0 && bytes % STEREO_BYTES == 0 ? 2 : 0;
    }

    private static int frames(byte[] pcm) {
        return pcm.length == MONO_BYTES ? 1 : pcm.length / STEREO_BYTES;
    }

    synchronized void offer(byte[] pcm) {
        if (closed || !enabled || pcm == null || channels(pcm.length) == 0) return;
        int count = frames(pcm);
        while (!queue.isEmpty() && queuedFrames + count > MAX_QUEUED_FRAMES) {
            queuedFrames -= frames(queue.removeFirst());
        }
        queue.addLast(pcm);
        queuedFrames += count;
        notify();
    }

    synchronized void setEnabled(boolean value) {
        if (enabled == value) return;
        enabled = value;
        if (!enabled) {
            queue.clear();
            queuedFrames = 0;
            reset = true;
            notify();
        }
    }

    private synchronized byte[] nextPacket() throws InterruptedException {
        while (!closed && !reset && queue.isEmpty()) wait();
        if (closed || reset) {
            reset = false;
            return null;
        }
        byte[] pcm = queue.removeFirst();
        queuedFrames -= frames(pcm);
        return pcm;
    }

    private static AudioTrack openTrack(int channels) {
        int mask = channels == 2 ? AudioFormat.CHANNEL_OUT_STEREO : AudioFormat.CHANNEL_OUT_MONO;
        int minimum = AudioTrack.getMinBufferSize(SAMPLE_RATE, mask, AudioFormat.ENCODING_PCM_16BIT);
        int frameBytes = channels * MONO_BYTES;
        int capacity = Math.max(10, (minimum + frameBytes - 1) / frameBytes) * frameBytes;
        return new AudioTrack.Builder()
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
                .setAudioFormat(new AudioFormat.Builder().setSampleRate(SAMPLE_RATE)
                        .setChannelMask(mask).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                .setBufferSizeInBytes(capacity).setTransferMode(AudioTrack.MODE_STREAM).build();
    }

    private void play() {
        try {
            Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
        } catch (SecurityException denied) {
            Log.w("CrossDesk", "Keeping default audio thread priority", denied);
        }
        AudioTrack track = null;
        long retryAfter = 0;
        try {
            while (!closed) {
                byte[] data = nextPacket();
                int channels = data == null ? 0 : channels(data.length);
                try {
                    if (track != null && track.getChannelCount() != channels) {
                        track.pause();
                        track.flush();
                        track.release();
                        track = null;
                    }
                    if (data == null) {
                        retryAfter = 0;
                        continue;
                    }
                    if (track == null) {
                        if (SystemClock.elapsedRealtime() < retryAfter) continue;
                        track = openTrack(channels);
                        // Keep 100 ms of capacity without waiting that long on
                        // startup or after an underrun on Android 12 and up.
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                            track.setStartThresholdInFrames(3 * SAMPLES_PER_FRAME);
                        }
                        track.play();
                    }
                    int frameBytes = channels * MONO_BYTES;
                    int offset = 0;
                    while (!closed && !reset && offset < data.length) {
                        int length = frameBytes - offset % frameBytes;
                        int written = track.write(data, offset, length, AudioTrack.WRITE_BLOCKING);
                        if (written <= 0) {
                            Log.w("CrossDesk", "AudioTrack write failed: " + written);
                            track.release();
                            track = null;
                            retryAfter = SystemClock.elapsedRealtime() + 250;
                            break;
                        }
                        offset += written;
                    }
                } catch (IllegalArgumentException | IllegalStateException | UnsupportedOperationException error) {
                    // Discard stale audio while the output route is unavailable.
                    if (track != null) track.release();
                    track = null;
                    Log.w("CrossDesk", "Audio output unavailable", error);
                    retryAfter = SystemClock.elapsedRealtime() + 1000;
                }
            }
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        } finally {
            if (track != null) track.release();
        }
    }

    @Override public synchronized void close() {
        closed = true;
        queue.clear();
        notify();
    }
}
