package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

public class HostCapturePlanTest {
    private static final HostCapturePlan.Encoder AVC = (w, h, fps) -> true;

    private static void expect(HostCapturePlan plan, int width, int height, int fps) {
        assertEquals(width, plan.width);
        assertEquals(height, plan.height);
        assertEquals(fps, plan.fps);
    }

    @Test public void retainsTallPhonePixelsAndSupportsLiveTiers() {
        expect(HostCapturePlan.select(1440, 3200, 2, 60, AVC), 1440, 3200, 60);
        expect(HostCapturePlan.select(3200, 1440, 2, 120, AVC), 3200, 1440, 60);
        expect(HostCapturePlan.select(1440, 3200, 1, 60, AVC), 1080, 2400, 60);
        expect(HostCapturePlan.select(1440, 3200, 0, 30, AVC), 720, 1600, 30);
        expect(HostCapturePlan.select(7680, 4320, 2, 60, AVC), 3840, 2160, 60);
        expect(HostCapturePlan.select(600, 901, 2, 60, AVC), 600, 900, 60);
    }

    @Test public void unsupportedEncodersKeepABoundedPath() {
        expect(HostCapturePlan.select(1440, 3200, 2, 60,
                (w, h, fps) -> w <= 1080), 1080, 2400, 60);
        expect(HostCapturePlan.select(1440, 3200, 2, 60,
                (w, h, fps) -> fps <= 30), 1440, 3200, 30);
        expect(HostCapturePlan.select(1440, 3200, 2, 60,
                (w, h, fps) -> false), 864, 1920, 30);
    }

    @Test public void surfacePreservesPixelsBeforeReducingResolution() {
        expect(HostCapturePlan.surface(1440, 3200, 2, 120, AVC), 1440, 3200, 120);
        expect(HostCapturePlan.surface(3200, 1440, 2, 90, AVC), 3200, 1440, 90);
        expect(HostCapturePlan.surface(1440, 3200, 1, 144, AVC), 1080, 2400, 120);
        expect(HostCapturePlan.surface(1440, 3200, 2, 120,
                (w, h, fps) -> w <= 1080 || fps <= 60), 1440, 3200, 60);
        expect(HostCapturePlan.surface(1440, 3200, 2, 60,
                (w, h, fps) -> w <= 1080), 1080, 2400, 60);
        assertNull(HostCapturePlan.surface(1440, 3200, 2, 120, (w, h, fps) -> false));
    }

    @Test public void capTracksRealPanelModeAndKeepsLowerTierLimits() {
        var full = HostCapturePlan.surface(3200, 2136, 2, 120, AVC);
        expect(full, 3200, 2136, 120);
        assertTrue(full.mirrorPaces(144.0f, 120.00001f));
        assertFalse(full.mirrorPaces(144.0f, 144.0f));
        assertFalse(full.mirrorPaces(144.0f, 0.0f));
        assertTrue(full.mirrorPaces(120.0f, 120.0f));
        var lower = HostCapturePlan.surface(3200, 2136, 2, 90, AVC);
        assertTrue(lower.mirrorPaces(144.0f, 90.0f));
        assertFalse(lower.mirrorPaces(120.0f, 120.0f));
        var half = HostCapturePlan.surface(3200, 2136, 2, 60, AVC);
        assertTrue(half.mirrorPaces(144.0f, 120.0f));
        assertFalse(half.mirrorPaces(144.0f, 144.0f));
    }

    @Test public void measureMirrorRateFromCaptureTimeAcrossBurstsAndIdle() {
        var rate = new HostCapturePlan.MirrorRate();
        for (int i = 0; i < 90; i++) {
            assertFalse(rate.exceeds(60, 1000 + i * 1_000_000L / 60));
        }
        assertFalse(rate.exceeds(60, 4_000_000L));
        for (int i = 1; i < 60; i++) {
            assertFalse(rate.exceeds(60, 4_000_000L + i * 1_000_000L / 120));
        }
        assertTrue(rate.exceeds(60, 4_500_000L));
        assertFalse(rate.exceeds(60, 2L));
    }

    @Test public void pacingAccountsForCallbackJitterAndIdle() {
        long next = 0;
        for (int i = 0; i < 60; ++i)
            next = HostCapturePlan.nextDeadlineUs(next, 1000 + i * 1000 / 60 + i % 3, 60);
        assertTrue(Math.abs(2_000_000L - next) <= 60);
        assertEquals(5_016_666L, HostCapturePlan.nextDeadlineUs(next, 5000, 60));
    }
}
