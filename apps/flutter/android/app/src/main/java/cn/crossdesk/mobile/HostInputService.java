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
import android.os.RemoteException;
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
    private static final java.util.Set<Runnable> observers = new java.util.LinkedHashSet<>();

    static void observe(Runnable observer) { observers.add(observer); }
    static void unobserve(Runnable observer) { observers.remove(observer); }

    private static void notifyAvailability() {
        for (Runnable observer : new java.util.ArrayList<>(observers)) observer.run();
    }

    static boolean active(long ticket) {
        return connected != null && connected.owns(ticket);
    }

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Point size = new Point();
    private Context displayContext;
    private HostInputSession session;
    private StrokeDescription stroke;
    private IHostMirror direct;
    private boolean targeted, localPage;
    private final boolean[] physical = new boolean[256];
    private long lastRouteAt;
    private String route;
    // Local, per-session diagnostic totals only. No screen contents,
    // app identifiers, coordinates or key codes enter the diagnostic report.
    private int received, completed, rejected, interrupted, localDrops, displayDrops;
    @Override protected void dump(java.io.FileDescriptor fd, java.io.PrintWriter out, String[] args) {
        out.println("Farlink gestures: active=" + (session != null)
                + " local=" + localPage
                + " size=" + size.x + "x" + size.y
                + " down=" + received + " completed=" + completed
                + " rejected=" + rejected + " cancelled=" + interrupted
                + " localDrops=" + localDrops
                + " displayDrops=" + displayDrops);
    }
    private final Runnable releaseTimeout = this::release;

    static boolean available() {
        return connected != null;
    }

    // Only an opaque number goes back to the controller. Never send editor
    // contents, hint text, package names or even the selection.
    private HostTransport editorPeer;
    private static int nextEditor;
    private int editor;

    @Override public android.accessibilityservice.InputMethod onCreateInputMethod() {
        return HostEditor.create(this);
    }

    void editorChanged(boolean focused) {
        editor = 0;
        if (editorPeer == null) return;
        if (focused && !localPage && session != null) {
            nextEditor = nextEditor == Integer.MAX_VALUE ? 1 : nextEditor + 1;
            editor = nextEditor;
        }
        editorPeer.editor(editor);
    }

    static boolean begin(long ticket, boolean hostVisible, HostTransport peer) {
        HostInputService service = connected;
        if (service == null || ticket == 0 || service.session != null || !service.unlocked()) return false;
        service.session = new HostInputSession(ticket, SystemClock.uptimeMillis());
        service.lastRouteAt = service.session.startedAt;
        service.localPage = hostVisible;
        service.editorPeer = peer;
        service.route = null;
        // Only optional physical keys need an app target. Failure to receive
        // package hints must never disable the approved gesture connection.
        service.direct = HostProjectionService.input(ticket);
        if (!service.listen(true)) service.direct = null;
        service.received = service.completed = service.rejected = service.interrupted = 0;
        service.localDrops = service.displayDrops = 0;
        return service.session != null;
    }

    // Farlink's own lifecycle protects the local controls even on devices
    // that emit no accessibility event when leaving the consent screen.
    static void hostVisible(long ticket, boolean visible) {
        HostInputService service = connected;
        if (service == null || !service.owns(ticket) || service.localPage == visible) return;
        service.localPage = visible;
        if (visible) {
            service.editorChanged(false);
            service.resetInput();
            service.route = null;
            service.setTarget(null);
        }
    }

    static void end(long ticket) {
        HostInputService service = connected;
        if (service != null && service.owns(ticket)) service.stop();
    }

    static void mouse(long ticket, int flag, float x, float y, float delta, boolean horizontal) {
        HostInputService service = connected;
        if (service == null || !service.owns(ticket)) return;
        if (flag == HostInputSession.MOVE && !service.session.dragging()) return;
        if (!service.ready()) {
            if (flag == HostInputSession.LEFT_DOWN) {
                if (service.localPage) ++service.localDrops;
                else ++service.displayDrops;
            }
            return;
        }
        if (flag == HostInputSession.LEFT_DOWN) ++service.received;
        if (!HostInputSession.valid(x, y)) {
            if (flag == HostInputSession.LEFT_UP) service.release();
            return;
        }
        // Android owns hit testing. UID-targeted touch silently drops
        // launcher gestures that also have to reach a wallpaper window.
        // Use the same single gesture stream in both capture modes.
        HostInputSession.Navigation action = service.session.mouse(flag, x, y, delta, horizontal);
        if (action != null) service.navigate(action);
        else service.dispatchNext();
    }

    static void key(long ticket, int vk, boolean down) {
        HostInputService service = connected;
        if (service == null || !service.owns(ticket) || !service.ready()) return;
        if (vk < 0 || vk >= service.physical.length) return;
        if (service.session.held(vk) == down) {
            // Repeats are distinct down events on the reliable keyboard
            // stream. Only repeat in an open editor, never repeat navigation.
            if (down && service.editor != 0 && !service.session.shortcut()
                    && HostTargetInput.keyCode(vk) != 0 && Build.VERSION.SDK_INT >= 33)
                HostEditor.deliver(service, service.session, vk, null);
            return;
        }
        HostInputSession.Navigation action = service.session.key(vk, down);
        if (action != null) {
            service.navigate(action);
            return;
        }
        if (HostTargetInput.keyCode(vk) == 0) return;
        if (down && Build.VERSION.SDK_INT >= 33
                && HostEditor.deliver(service, service.session, vk, null)) return;
        // Games and non-editor surfaces may use the UID-scoped physical path.
        // Release only keys that were actually delivered through this path.
        if (service.targeted && (down ? !service.session.shortcut() : service.physical[vk])) {
            try { service.physical[vk] = service.direct.key(vk, down) && down; }
            catch (RemoteException | RuntimeException unavailable) { service.setTarget(null); }
        }
    }

    static void text(long ticket, String text, int editor) {
        HostInputService service = connected;
        if (Build.VERSION.SDK_INT < 33 || service == null || !service.owns(ticket)
                || (editor != 0 && editor != service.editor)
                || text == null || text.isEmpty() || !service.ready()) return;
        HostEditor.deliver(service, service.session, 0, text);
    }

    // The target comes exclusively from the local accessibility event, never
    // from the remote peer. Only a locally approved control ticket gets a binder.
    private void setTarget(String name) {
        targeted = false;
        java.util.Arrays.fill(physical, false);
        if (direct == null) return;
        try { targeted = direct.target(name); }
        catch (RemoteException | RuntimeException unavailable) { direct = null; }
    }

    private boolean owns(long ticket) {
        return session != null && session.owns(ticket);
    }

    @Override protected void onServiceConnected() {
        super.onServiceConnected();
        if (connected != null) connected.disconnect();
        connected = this;
        notifyAvailability();
    }

    @Override public void onInterrupt() {
        stop();
        notifyAvailability();
    }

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
        if (connected == this) {
            connected = null;
            notifyAvailability();
        }
    }

    private void stop() {
        if (session == null) return;
        release();
        setTarget(null);
        direct = null;
        editorChanged(false);
        editorPeer = null;
        session = null;
        route = null;
        localPage = false;
        size.set(0, 0);
        displayContext = null;
        listen(false);
    }

    private boolean listen(boolean active) {
        try {
            AccessibilityServiceInfo info = getServiceInfo();
            if (info == null) return false;
            info.eventTypes = active && direct != null ? AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED : 0;
            if (Build.VERSION.SDK_INT >= 33) {
                if (active) info.flags |= AccessibilityServiceInfo.FLAG_INPUT_METHOD_EDITOR;
                else info.flags &= ~AccessibilityServiceInfo.FLAG_INPUT_METHOD_EDITOR;
            }
            setServiceInfo(info);
            return true;
        } catch (RuntimeException disconnected) {
            return false;
        }
    }

    @Override public void onAccessibilityEvent(AccessibilityEvent event) {
        if (session == null || direct == null || event.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED
                || event.getEventTime() < lastRouteAt
                || (Build.VERSION.SDK_INT >= 33 && event.getDisplayId() != Display.DEFAULT_DISPLAY)
                || (Build.VERSION.SDK_INT >= 28 && event.getContentChangeTypes()
                    == AccessibilityEvent.CONTENT_CHANGE_TYPE_PANE_DISAPPEARED)) return;

        // Route enhanced keyboard events only. A launcher, overlay or
        // rotation notification must never cancel a touch or disable input.
        CharSequence pkg = event.getPackageName();
        lastRouteAt = event.getEventTime();
        String next = HostTargetInput.protectedPackage(getPackageName(), pkg) ? null : pkg.toString();
        if (java.util.Objects.equals(route, next)) return;
        route = next;
        setTarget(next);
    }

    private void resetInput() {
        forgetStroke();
        session.resetInput();
    }

    private boolean unlocked() {
        PowerManager power = getSystemService(PowerManager.class);
        KeyguardManager guard = getSystemService(KeyguardManager.class);
        return power != null && guard != null && power.isInteractive()
                && !guard.isKeyguardLocked() && !guard.isDeviceLocked();
    }

    private boolean ready() {
        if (session == null || localPage) return false;
        try {
            if (displayReady()) return true;
        } catch (RuntimeException unavailable) {
            session.resetInput();
        }
        forgetStroke();
        return false;
    }

    @SuppressWarnings("deprecation")
    private boolean displayReady() {
        DisplayManager manager = getSystemService(DisplayManager.class);
        Display display = manager == null ? null : manager.getDisplay(Display.DEFAULT_DISPLAY);
        if (!unlocked() || display == null || !display.isValid() || display.getState() != Display.STATE_ON) {
            session.resetInput();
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
        int rotation = display.getRotation();
        return session.ready(size.x, size.y, rotation, SystemClock.uptimeMillis());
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
            notifyAvailability();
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
                    if (!step.keepDown) {
                        main.removeCallbacks(releaseTimeout);
                        ++completed;
                    }
                    if (ready()) dispatchNext();
                }

                @Override public void onCancelled(GestureDescription gesture) {
                    if (session != null && session.complete(step)) {
                        ++interrupted;
                        cancel();
                    }
                }
            }, main)) {
                ++rejected;
                cancel();
                return;
            }
            stroke = step.keepDown ? next : null;
            main.removeCallbacks(releaseTimeout);
            main.postDelayed(releaseTimeout, step.keepDown ? 10000 : 1000);
        } catch (RuntimeException failure) {
            ++rejected;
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
