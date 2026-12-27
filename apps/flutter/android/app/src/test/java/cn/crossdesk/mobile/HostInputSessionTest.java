package cn.crossdesk.mobile;

import static cn.crossdesk.mobile.HostInputSession.*;
import static cn.crossdesk.mobile.HostInputSession.Navigation.*;

/** Run with Gradle or the standalone JVM harness with assertions enabled. */
public final class HostInputSessionTest {
    @org.junit.Test public void gesturePolicy() { main(new String[0]); }

    public static void main(String[] args) {
        if (!HostInputSessionTest.class.desiredAssertionStatus()) throw new AssertionError("Use -ea");
        ticketAndWindow();
        delayedPaneTeardown();
        reorderedActivitySwitches();
        tapAndDrag();
        cancellationAndRotation();
        wheel();
        navigation();
    }

    private static HostInputSession active() {
        HostInputSession s = new HostInputSession(41, 100);
        s.window(true, 101);
        assert s.ready(1001, 2001, 0, 400);
        return s;
    }

    private static void ticketAndWindow() {
        HostInputSession s = new HostInputSession(41, 100);
        assert s.owns(41) && !s.owns(0) && !s.owns(42);
        assert !s.ready(1001, 2001, 0, 400);
        s.window(true, 401);
        assert !s.ready(1001, 2001, 0, 410);
        assert s.ready(1001, 2001, 0, 700);
        s.window(false, 701);
        assert !s.ready(1001, 2001, 0, 10000);
        assert ordinaryWindow("host", "example.app", "example.MainActivity");
        for (String pkg : new String[] {null, "", "host", "android", "com.android.systemui",
                "com.android.settings", "com.google.android.permissioncontroller",
                "com.android.packageinstaller", "com.vendor.securitycenter"}) {
            assert !ordinaryWindow("host", pkg, "example.MainActivity");
        }
        for (String cls : new String[] {null, "", "android.view.View", "AlertDialog",
                "PopupWindow", "AuthOverlay", "MediaProjectionActivity", "GrantPermissionsActivity"}) {
            assert !ordinaryWindow("host", "example.app", cls);
        }
    }

    private static void delayedPaneTeardown() {
        HostInputSession s = new HostInputSession(42, 100);
        assert !s.windowEvent(99, false, true, 110);
        assert !s.windowEvent(110, true, true, 110);
        assert !s.ready(1080, 2400, 0, 500);
        // Real switch order: destination Activity, then the old Flutter
        // FrameLayout disappears 229 ms later. No further event is guaranteed.
        assert s.windowEvent(1480, false, true, 1480);
        assert !s.windowEvent(1709, true, false, 1709);
        assert !s.ready(1080, 2400, 0, 1729);
        assert s.ready(1080, 2400, 0, 1730);
        s.mouse(LEFT_DOWN, .25f, .5f, 0, false);
        Step pressed = s.next();
        assert !s.windowEvent(1750, true, false, 1750);
        assert s.dragging() && s.complete(pressed);
        // Farlink itself, a real overlay or a permission dialog still revokes
        // the grant, and neither a stale Activity nor dismissal restores it.
        assert s.windowEvent(1820, false, false, 1820);
        assert !s.dragging() && !s.windowEvent(1819, false, true, 1821);
        assert !s.windowEvent(1900, true, true, 1900);
        assert !s.ready(1080, 2400, 0, 3000);
        assert s.windowEvent(4475, false, true, 4475);
        assert !s.windowEvent(4742, true, false, 4742);
        assert s.ready(1080, 2400, 0, 4742);
    }

    private static void reorderedActivitySwitches() {
        // Xiaomi 15S Pro: the splash FrameLayout is delivered out of order
        // and the outgoing Farlink pane vanishes after the settle interval.
        HostInputSession s = new HostInputSession(22, 0);
        assert s.windowEvent(898, false, true, 898);
        assert s.windowEvent(938, false, true, 938);
        assert !s.windowEvent(776, false, false, 950);
        assert !s.windowEvent(1419, true, false, 1419);
        assert s.ready(1440, 3200, 0, 1420);
        assert s.windowEvent(2462, false, false, 2462);
        assert !s.windowEvent(2439, false, true, 2470);
        assert s.windowEvent(2487, false, false, 2487);
        assert !s.ready(1440, 3200, 0, 4000);
        assert s.windowEvent(4320, false, true, 4320);
        assert s.windowEvent(4345, false, true, 4345);
        assert !s.windowEvent(4933, true, false, 4933);
        assert s.ready(1440, 3200, 0, 4934);
        s.mouse(LEFT_DOWN, .4f, .6f, 0, false);
        assert s.complete(s.next());
        s.mouse(LEFT_UP, .4f, .6f, 0, false);
        assert s.complete(s.next());
        assert s.key(0x1b, true) == BACK;
    }

    private static void tapAndDrag() {
        HostInputSession s = active();
        s.mouse(0, 0, 1, 0, false);
        s.mouse(2, 0, 1, 0, false);
        s.mouse(9, 1, 1, 0, false);
        for (float bad : new float[] {-1, 1.01f, Float.NaN, Float.POSITIVE_INFINITY}) {
            s.mouse(1, bad, 0, 0, false);
            s.mouse(1, 0, bad, 0, false);
        }
        assert s.next() == null;
        s.mouse(1, 0, 1, 0, false);
        Step down = s.next();
        assert down.keepDown && !down.continuation && down.x == 0 && down.y == 2000;
        s.mouse(2, 0, 1, 0, false);
        assert s.next() == null && s.complete(down);
        Step up = s.next();
        assert up.continuation && !up.keepDown && up.x == up.toX && up.y == up.toY;
        assert s.complete(up) && s.next() == null;

        s.mouse(1, .25f, .75f, 0, false);
        assert s.complete(s.next());
        assert s.next() == null && s.dragging(); // No synthetic moves during a long press.
        s.mouse(0, .5f, .5f, 0, false);
        Step drag = s.next();
        assert drag.continuation && drag.keepDown && drag.x == 250 && drag.y == 1500;
        s.mouse(0, .6f, .6f, 0, false);
        s.mouse(0, .7f, .7f, 0, false);
        s.mouse(2, .8f, .8f, 0, false);
        assert s.next() == null && s.complete(drag);
        Step last = s.next();
        assert last.continuation && !last.keepDown && last.x == 500 && last.y == 1000;
        assert last.toX == 800 && last.toY == 1600;
    }

    private static void cancellationAndRotation() {
        HostInputSession s = active();
        s.mouse(1, .5f, 1, 0, false);
        Step previous = s.next();
        s.mouse(0, 1, 0, 0, false);
        Step stop = s.release();
        assert stop.continuation && !stop.keepDown && stop.toX == 500 && stop.toY == 2000;
        s.cancel();
        assert !s.complete(previous) && s.next() == null && s.release() == null;
        s.mouse(1, 0, 0, 0, false);
        Step stale = s.next();
        assert !s.ready(2001, 1001, 1, 500);
        assert s.ready(2001, 1001, 1, 800);
        s.mouse(1, 1, 1, 0, false);
        Step current = s.next();
        assert !s.complete(stale) && !active().complete(current);
        assert current.x == 2000 && current.y == 1000;
        s.window(false, 900);
        assert !s.complete(current) && s.next() == null && s.release() == null;
    }

    private static void wheel() {
        HostInputSession s = active();
        s.mouse(7, .5f, 1, Float.NaN, false);
        s.mouse(7, .5f, 1, Float.POSITIVE_INFINITY, false);
        s.mouse(7, .5f, 1, 5, false);
        assert s.next() == null;
        s.mouse(7, .5f, 1, 115, false);
        Step vertical = s.next();
        assert !vertical.keepDown && !vertical.continuation && vertical.toX == vertical.x;
        assert vertical.toY - vertical.y == 360 && vertical.toY < 2000;
        s.mouse(8, 0, .25f, -120, false);
        assert s.next() == null && s.complete(vertical);
        Step horizontal = s.next();
        assert horizontal.toY == horizontal.y && horizontal.x - horizontal.toX == 180;
        assert horizontal.toX > 0 && s.complete(horizontal);
        s.mouse(7, 1, 1, Float.MAX_VALUE, true);
        Step bounded = s.next();
        assert bounded.x < bounded.toX && bounded.toX < 1000;
    }

    private static void navigation() {
        HostInputSession s = active();
        assert s.mouse(3, .5f, .5f, 0, false) == BACK;
        assert s.mouse(4, .5f, .5f, 0, false) == null;
        assert s.mouse(5, .5f, .5f, 0, false) == RECENTS;
        assert s.key(0x1b, true) == BACK && s.key(0x1b, true) == null;
        assert s.key(0x1b, false) == null && s.key(0xa6, true) == BACK;
        assert s.key(0x24, true) == HOME && s.key(0x5d, true) == RECENTS;
        assert s.key(0x12, true) == null && s.key(9, true) == RECENTS;
        assert s.key(0x41, true) == null && s.key(0x100, true) == null;
    }
}
