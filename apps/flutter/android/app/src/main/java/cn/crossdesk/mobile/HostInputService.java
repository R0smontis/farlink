package cn.crossdesk.mobile;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.accessibilityservice.GestureDescription;
import android.accessibilityservice.GestureDescription.StrokeDescription;
import android.app.KeyguardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.Path;
import android.graphics.Point;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.view.Display;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityEvent;

/**
 * Default-display input only. All entry points, including gesture results, run on main.
 * The host owns consent, full-display capture and ticket expiry. Never start from a
 * service lifecycle event, or restore a ticket after accessibility is re-enabled.
 */
public final class HostInputService extends AccessibilityService {
    private static HostInputService connected;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Point size = new Point();
    private Context displayContext;
    private HostInputSession session;
    private StrokeDescription stroke;
    private final Runnable releaseTimeout = this::release;

    static boolean available() {
        return connected != null;
    }

    static boolean begin(long ticket) {
        HostInputService service = connected;
        if (service == null || ticket == 0 || service.session != null || !service.unlocked()) return false;
        service.session = new HostInputSession(ticket, SystemClock.uptimeMillis());
        if (!service.listen(true)) service.session = null;
        return service.session != null;
    }

    static void end(long ticket) {
        HostInputService service = connected;
        if (service != null && service.owns(ticket)) service.stop();
    }

    static void mouse(long ticket, int flag, float x, float y, float delta, boolean horizontal) {
        HostInputService service = connected;
        if (service == null || !service.owns(ticket)) return;
        if (flag == HostInputSession.MOVE && !service.session.dragging()) return;
        if (!service.ready()) return;
        if (!HostInputSession.valid(x, y)) {
            if (flag == HostInputSession.LEFT_UP) service.release();
            return;
        }
        HostInputSession.Navigation action = service.session.mouse(flag, x, y, delta, horizontal);
        if (action != null) service.navigate(action);
        else service.dispatchNext();
    }

    static void key(long ticket, int vk, boolean down) {
        HostInputService service = connected;
        if (service == null || !service.owns(ticket) || !service.ready()) return;
        HostInputSession.Navigation action = service.session.key(vk, down);
        if (action != null) service.navigate(action);
    }

    private boolean owns(long ticket) {
        return session != null && session.owns(ticket);
    }

    @Override protected void onServiceConnected() {
        super.onServiceConnected();
        if (connected != null) connected.disconnect();
        connected = this;
    }

    @Override public void onInterrupt() { stop(); }

    @Override public boolean onUnbind(Intent intent) {
        disconnect();
        return super.onUnbind(intent);
    }

    @Override public void onDestroy() {
        disconnect();
        super.onDestroy();
    }

    private void disconnect() {
        stop();
        if (connected == this) connected = null;
    }

    private void stop() {
        if (session == null) return;
        release();
        session = null;
        displayContext = null;
        listen(false);
    }

    private boolean listen(boolean active) {
        try {
            AccessibilityServiceInfo info = getServiceInfo();
            if (info == null) return false;
            info.eventTypes = active ? AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED : 0;
            setServiceInfo(info);
            return true;
        } catch (RuntimeException disconnected) {
            return false;
        }
    }

    @Override public void onAccessibilityEvent(AccessibilityEvent event) {
        if (session == null || event.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED
                || event.getEventTime() < session.startedAt) return;
        // Only transient metadata. Never request window trees, text or event sources.
        // Only a pure disappearance is non-authoritative. Mixed changes
        // (in particular an appearing pane) still need all safety checks.
        boolean disappeared = Build.VERSION.SDK_INT >= 28 && event.getContentChangeTypes()
                == AccessibilityEvent.CONTENT_CHANGE_TYPE_PANE_DISAPPEARED;
        boolean safe = event.isFullScreen()
                && (Build.VERSION.SDK_INT < 33 || event.getDisplayId() == Display.DEFAULT_DISPLAY)
                && unlocked() && HostInputSession.ordinaryWindow(getPackageName(),
                        event.getPackageName(), event.getClassName());
        if (session.windowEvent(event.getEventTime(), disappeared, safe, SystemClock.uptimeMillis())) {
            forgetStroke();
        }
    }

    private boolean unlocked() {
        PowerManager power = getSystemService(PowerManager.class);
        KeyguardManager guard = getSystemService(KeyguardManager.class);
        return power != null && guard != null && power.isInteractive()
                && !guard.isKeyguardLocked() && !guard.isDeviceLocked();
    }

    private boolean ready() {
        if (session == null) return false;
        try {
            if (displayReady()) return true;
        } catch (RuntimeException unavailable) {
            session.window(false, SystemClock.uptimeMillis());
        }
        forgetStroke();
        return false;
    }

    @SuppressWarnings("deprecation")
    private boolean displayReady() {
        DisplayManager manager = getSystemService(DisplayManager.class);
        Display display = manager == null ? null : manager.getDisplay(Display.DEFAULT_DISPLAY);
        if (!unlocked() || display == null || !display.isValid() || display.getState() != Display.STATE_ON) {
            session.window(false, SystemClock.uptimeMillis());
            return false;
        }
        // Use the same full-display bounds as HostProjectionCapture, including system bars.
        if (Build.VERSION.SDK_INT >= 30) {
            if (displayContext == null) {
                displayContext = createDisplayContext(display)
                        .createWindowContext(WindowManager.LayoutParams.TYPE_APPLICATION, null);
            }
            Rect bounds = displayContext.getSystemService(WindowManager.class)
                    .getMaximumWindowMetrics().getBounds();
            size.set(bounds.width(), bounds.height());
        } else {
            display.getRealSize(size);
        }
        return session.ready(size.x, size.y, display.getRotation(), SystemClock.uptimeMillis());
    }

    private void navigate(HostInputSession.Navigation action) {
        int global = switch (action) {
            case BACK -> GLOBAL_ACTION_BACK;
            case HOME -> GLOBAL_ACTION_HOME;
            case RECENTS -> GLOBAL_ACTION_RECENTS;
        };
        try {
            performGlobalAction(global);
        } catch (RuntimeException disconnected) {
            stop();
        }
    }

    private void dispatchNext() {
        dispatch(session.next());
    }

    private void dispatch(HostInputSession.Step step) {
        if (step == null) return;
        if (step.continuation && stroke == null) {
            cancel();
            return;
        }
        Path path = new Path();
        path.moveTo(step.x, step.y);
        if (step.x != step.toX || step.y != step.toY) path.lineTo(step.toX, step.toY);
        try {
            StrokeDescription next = step.continuation
                    ? stroke.continueStroke(path, 0, step.millis, step.keepDown)
                    : new StrokeDescription(path, 0, step.millis, step.keepDown);
            GestureDescription gesture = new GestureDescription.Builder().addStroke(next).build();
            if (!dispatchGesture(gesture, new GestureResultCallback() {
                @Override public void onCompleted(GestureDescription gesture) {
                    if (session == null || !session.complete(step)) return;
                    if (!step.keepDown) main.removeCallbacks(releaseTimeout);
                    if (ready()) dispatchNext();
                }

                @Override public void onCancelled(GestureDescription gesture) {
                    if (session != null && session.complete(step)) cancel();
                }
            }, main)) {
                cancel();
                return;
            }
            stroke = step.keepDown ? next : null;
            main.removeCallbacks(releaseTimeout);
            main.postDelayed(releaseTimeout, step.keepDown ? 10000 : 1000);
        } catch (RuntimeException rejected) {
            cancel();
        }
    }

    private void forgetStroke() {
        main.removeCallbacks(releaseTimeout);
        stroke = null;
    }

    private void cancel() {
        forgetStroke();
        session.cancel();
    }

    // A continued pointer stays down between gestures. Terminate only that pointer at
    // its last submitted position, never send queued motion or a new tap on teardown.
    private void release() {
        if (stroke != null && ready()) {
            dispatch(session.release());
        }
        cancel();
    }
}
