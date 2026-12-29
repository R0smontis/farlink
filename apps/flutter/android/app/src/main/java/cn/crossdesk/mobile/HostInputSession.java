package cn.crossdesk.mobile;

import java.util.Arrays;

/** Main-thread state for one approved host session. No state survives service reconnection. */
final class HostInputSession {
    // libs/wire/include/remote_action.h MouseFlag. This host accepts absolute input only.
    static final int MOVE = 0, LEFT_DOWN = 1, LEFT_UP = 2, RIGHT_DOWN = 3, RIGHT_UP = 4,
            MIDDLE_DOWN = 5, MIDDLE_UP = 6, WHEEL_VERTICAL = 7, WHEEL_HORIZONTAL = 8;
    enum Navigation { BACK, HOME, RECENTS }

    private final long ticket;
    final long startedAt;
    private long readyAt;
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
    }

    boolean owns(long candidate) {
        return candidate != 0 && candidate == ticket;
    }

    void resetInput() {
        cancel();
        Arrays.fill(keys, false);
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
        return w > 1 && h > 1 && now >= readyAt;
    }

    boolean held(int vk) { return vk >= 0 && vk < keys.length && keys[vk]; }

    boolean shift() { return keys[0x10] || keys[0xa0] || keys[0xa1]; }

    boolean shortcut() {
        return keys[0x11] || keys[0x12] || keys[0x5b] || keys[0x5c]
                || keys[0xa2] || keys[0xa3] || keys[0xa4] || keys[0xa5];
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
            pending = new Step(x, y, targetX, targetY, open ? 8 : 1, open, pressed);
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
