package cn.crossdesk.mobile;

import java.util.Arrays;
import java.util.Locale;

/** Main-thread state for one approved host session. No state survives service reconnection. */
final class HostInputSession {
    // libs/wire/include/remote_action.h MouseFlag. This host accepts absolute input only.
    static final int MOVE = 0, LEFT_DOWN = 1, LEFT_UP = 2, RIGHT_DOWN = 3, RIGHT_UP = 4,
            MIDDLE_DOWN = 5, MIDDLE_UP = 6, WHEEL_VERTICAL = 7, WHEEL_HORIZONTAL = 8;
    enum Navigation { BACK, HOME, RECENTS }

    private final long ticket;
    final long startedAt;
    private boolean allowed;
    private long readyAt;
    private long latestWindowAt;
    private int width, height, rotation;
    private final boolean[] keys = new boolean[256];

    // Only one outstanding stroke. Contiguous moves collapse to the latest destination.
    private boolean pressed, open;
    private int x, y, targetX, targetY;
    private Step pending;
    private float wheel;
    private boolean sideways;
    private int wheelX, wheelY;

    HostInputSession(long ticket, long startedAt) {
        this.ticket = ticket;
        this.startedAt = startedAt;
        this.latestWindowAt = startedAt;
    }

    boolean owns(long candidate) {
        return candidate != 0 && candidate == ticket;
    }

    static boolean ordinaryWindow(String owner, CharSequence packageName, CharSequence className) {
        if (packageName == null || className == null || packageName.length() == 0
                || className.length() == 0 || owner.contentEquals(packageName)) return false;
        String pkg = packageName.toString().toLowerCase(Locale.ROOT);
        String cls = className.toString().toLowerCase(Locale.ROOT);
        // Without window-content access we have only window-state metadata. Reject
        // ambiguous framework windows as well as known permission and system surfaces.
        return !pkg.equals("android") && !pkg.contains("systemui") && !pkg.contains("settings")
                && !pkg.contains("permission") && !pkg.contains("packageinstaller")
                && !pkg.contains("securitycenter") && !pkg.contains("keyguard")
                && !pkg.contains("overlay") && !pkg.contains("keychain")
                && !pkg.contains("intentresolver") && !pkg.contains("mediaprojection")
                && !pkg.contains("credential") && !pkg.contains("biometric")
                && !cls.startsWith("android.") && !cls.startsWith("com.android.internal.")
                && !cls.contains("dialog") && !cls.contains("popup") && !cls.contains("overlay")
                && !cls.contains("permission") && !cls.contains("mediaprojection")
                && !cls.contains("keyguard") && !cls.contains("credential")
                && !cls.contains("biometric");
    }

    // A departing pane can announce its disappearance *after* the next
    // Activity gained focus. That event identifies neither a new foreground
    // window nor a grant. It must not cancel a drag or restart the settle timer.
    boolean windowEvent(long eventAt, boolean paneDisappeared, boolean safe, long now) {
        if (paneDisappeared || eventAt < latestWindowAt) return false;
        latestWindowAt = eventAt;
        window(safe, now);
        return true;
    }

    void window(boolean safe, long now) {
        cancel();
        Arrays.fill(keys, false);
        allowed = safe;
        readyAt = now + 250; // Let window transitions and any follow-up prompts settle.
    }

    boolean ready(int w, int h, int orientation, long now) {
        if (width != w || height != h || rotation != orientation) {
            if (width != 0 && (open || pending != null)) {
                cancel();
                readyAt = now + 250;
            }
            wheel = 0;
            width = w;
            height = h;
            rotation = orientation;
        }
        return allowed && w > 1 && h > 1 && now >= readyAt;
    }

    Navigation key(int vk, boolean down) {
        if (vk < 0 || vk >= keys.length || keys[vk] == down) return null;
        keys[vk] = down;
        if (!down || pressed || pending != null) return null;
        return switch (vk) {
            case 0x1b, 0xa6 -> Navigation.BACK; // Escape, VK_BROWSER_BACK
            case 0x24 -> Navigation.HOME;
            case 0x5d -> Navigation.RECENTS; // VK_APPS
            case 0x09 -> keys[0x12] || keys[0xa4] || keys[0xa5] || keys[0x5b] || keys[0x5c]
                    ? Navigation.RECENTS : null;
            default -> null;
        };
    }

    static boolean valid(float nx, float ny) {
        return nx >= 0 && nx <= 1 && ny >= 0 && ny <= 1;
    }

    boolean dragging() {
        return pressed;
    }

    Navigation mouse(int flag, float nx, float ny, float delta, boolean horizontal) {
        if (!valid(nx, ny)) return null;
        int px = Math.round(nx * (width - 1));
        int py = Math.round(ny * (height - 1));
        switch (flag) {
            case LEFT_DOWN -> {
                if (pressed || pending != null) return null;
                pressed = true;
                x = targetX = px;
                y = targetY = py;
                wheel = 0;
            }
            case MOVE, LEFT_UP -> {
                if (!pressed) return null;
                targetX = px;
                targetY = py;
                if (flag == LEFT_UP) pressed = false;
            }
            case RIGHT_DOWN, MIDDLE_DOWN -> {
                if (!pressed && pending == null) {
                    return flag == RIGHT_DOWN ? Navigation.BACK : Navigation.RECENTS;
                }
            }
            case WHEEL_VERTICAL, WHEEL_HORIZONTAL -> {
                if (pressed || open || !Float.isFinite(delta) || delta == 0) return null;
                boolean axis = horizontal || flag == WHEEL_HORIZONTAL;
                if (sideways != axis) wheel = 0;
                sideways = axis;
                wheelX = px;
                wheelY = py;
                wheel = Math.max(-360, Math.min(360, wheel + delta));
            }
        }
        return null;
    }

    static final class Step {
        final int x, y, toX, toY, millis;
        final boolean continuation, keepDown;

        Step(int x, int y, int toX, int toY, int millis, boolean continuation, boolean keepDown) {
            this.x = x;
            this.y = y;
            this.toX = toX;
            this.toY = toY;
            this.millis = millis;
            this.continuation = continuation;
            this.keepDown = keepDown;
        }
    }

    Step next() {
        if (pending != null) return null;
        if (pressed || open) {
            if (pressed && open && targetX == x && targetY == y) return null;
            pending = new Step(x, y, targetX, targetY, open ? 24 : 1, open, pressed);
            x = targetX;
            y = targetY;
            open = pressed;
        } else if (Math.abs(wheel) >= 12) {
            // One 120-unit notch moves a finger by 18% of the axis. Shift the
            // whole swipe inwards near an edge so a scroll cannot become a tap.
            int extent = (sideways ? width : height) - 1;
            int distance = Math.round(extent * Math.copySign(
                    Math.max(0.05f, 0.18f * Math.abs(wheel) / 120), wheel));
            wheel = 0;
            int margin = extent / 16;
            int start = Math.max(margin - Math.min(distance, 0),
                    Math.min(extent - margin - Math.max(distance, 0), sideways ? wheelX : wheelY));
            pending = sideways
                    ? new Step(start, wheelY, start + distance, wheelY, 110, false, false)
                    : new Step(wheelX, start, wheelX, start + distance, 110, false, false);
        }
        return pending;
    }

    boolean complete(Step step) {
        if (step == null || pending != step) return false;
        pending = null;
        return true;
    }

    Step release() {
        return open ? new Step(x, y, x, y, 1, true, false) : null;
    }

    void cancel() {
        pressed = open = false;
        wheel = 0;
        pending = null;
    }
}
