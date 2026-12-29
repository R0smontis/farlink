package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.assertEquals;

public class HostPlaybackAudioTest {
    @Test public void monoFallbackProducesTenMillisecondsOfStereo() {
        byte[] mono = new byte[960], stereo = new byte[1920];
        for (int i = 0; i < mono.length; i++) mono[i] = (byte)(i * 31 + 128);
        HostPlaybackAudio.duplicateMono(mono, stereo);
        for (int i = 0; i < 480; i++) {
            for (int channel = 0; channel < 2; channel++) {
                assertEquals(mono[2 * i], stereo[4 * i + channel * 2]);
                assertEquals(mono[2 * i + 1], stereo[4 * i + channel * 2 + 1]);
            }
        }
    }
}
