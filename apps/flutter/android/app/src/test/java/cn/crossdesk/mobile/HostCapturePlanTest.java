package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

public class HostCapturePlanTest {
    @Test public void syncOutputCancelsStaleRequestsButAllowsAnotherLoss() {
        var sync = new HostCapturePlan.SyncRequests();
        assertTrue(sync.take(0, true, false));
        assertFalse(sync.take(8, true, false));
        assertFalse(sync.take(16, false, true));
        assertFalse(sync.take(105, false, false));
        assertTrue(sync.take(108, true, false));
        assertFalse(sync.take(110, true, false));
        assertTrue(sync.take(208, false, false));
        assertFalse(sync.take(211, false, true));
    }

    @Test public void ignoredSyncRequestsTriggerFallbackEvenWhileNewRequestsArrive() {
        var sync = new HostCapturePlan.SyncRequests();
        assertFalse(sync.timedOut(5000));
        assertTrue(sync.take(5000, true, false));
        assertTrue(sync.take(5900, true, false));
        assertFalse(sync.timedOut(5999));
        assertTrue(sync.timedOut(6000));
        assertFalse(sync.take(6001, false, true));
        assertFalse(sync.timedOut(9000));
    }

    @Test public void staticScreenIsNotAStallAndRecoveryIsBounded() {
        var throttle = new HostCapturePlan.Recovery();
        var none = HostCapturePlan.Recovery.Action.NONE;
        assertEquals(none, throttle.check(3000, true));
        throttle.output(4000);
        assertEquals(none, throttle.check(9000, false));
        assertEquals(HostCapturePlan.Recovery.Action.SYNC, throttle.check(11000, true));
        throttle.output(11200);
        assertEquals(none, throttle.check(13000, true));
        assertEquals(HostCapturePlan.Recovery.Action.SYNC, throttle.check(16000, true));
        assertEquals(HostCapturePlan.Recovery.Action.RESTART, throttle.check(18000, false));
        throttle.output(19000);
        assertEquals(none, throttle.check(25000, true));
    }

    @Test public void pressureDoesNotThrashOrReduceHealthySessions() {
        var pressure = new HostCapturePlan.Pressure();
        assertFalse(pressure.sample(false, 10));
        assertFalse(pressure.limited());
        assertTrue(pressure.sample(true, 1000));
        assertTrue(pressure.limited());
        assertFalse(pressure.sample(true, 12000));
        assertFalse(pressure.sample(false, 41999));
        assertTrue(pressure.sample(false, 42000));
        assertFalse(pressure.limited());
        assertFalse(pressure.sample(false, 43000));
    }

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

    @Test public void customViewportAndCadence() {
        expect(HostCapturePlan.bound(1440, 3200, 1920, 1080), 864, 1920, 0);
        expect(HostCapturePlan.bound(2560, 1440, 0, 0), 2560, 1440, 0);
        expect(HostCapturePlan.bound(1920, 1080, 3840, 2160), 1920, 1080, 0);
        expect(HostCapturePlan.surface(1920, 1080, 2, 75, AVC), 1920, 1080, 75);
        expect(HostCapturePlan.surface(1920, 1080, 2, 24, AVC), 1920, 1080, 24);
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
