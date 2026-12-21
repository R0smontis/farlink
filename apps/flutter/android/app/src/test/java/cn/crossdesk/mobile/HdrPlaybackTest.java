package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

public class HdrPlaybackTest {
    @Test public void lostSubscriptionRecoversWithoutClosingTheSurface() {
        HdrPlayback playback = HdrPlayback.STARTING.frame(false).frame(true);
        assertTrue(playback.active());
        playback = playback.frame(false);
        assertFalse(playback.active());
        assertTrue(playback.requested());
        assertTrue(playback.frame(true).timeout(true).active());
        playback = playback.timeout(true);
        assertEquals(HdrPlayback.RECOVERING, playback);
        assertTrue(playback.frame(false).frame(true).active());
        assertFalse(playback.frame(false).timeout(true).requested());
    }

    @Test public void noPqOrNoSurfaceDoesNotLoopOrAcceptLateFrames() {
        assertFalse(HdrPlayback.STARTING.frame(false).timeout(true).requested());
        HdrPlayback detached = HdrPlayback.PRESENTING.frame(false);
        assertFalse(detached.timeout(false).requested());
        assertFalse(HdrPlayback.OFF.frame(true).active());
    }
}
