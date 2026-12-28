// SPDX-License-Identifier: GPL-3.0-only
package cn.crossdesk.mobile;

import android.os.Handler;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.util.Arrays;

/** Only Android game-controller sources enter this path. No keyboard remaps. */
final class PhysicalGamepads implements Runnable {
    private static final class Pad {
        final int id;
        final String descriptor;
        final int slot;
        int buttons, hat, lt, rt, lx, ly, rx, ry;
        Pad(InputDevice d, int slot) {
            id = d.getId();
            descriptor = d.getDescriptor();
            this.slot = slot;
        }
    }
    private final Pad[] players = new Pad[4];
    private final Handler main;
    private NativeSession session;
    private long ticket;
    PhysicalGamepads(Handler main) { this.main = main; }

    void bind(NativeSession next, long generation) {
        if (session == next && ticket == generation) return;
        clear();
        if (next == null || generation <= 0) return;
        session = next;
        ticket = generation;
        run();
    }
    void clear() {
        main.removeCallbacks(this);
        for (Pad p : players) if (p != null) send(p, false);
        Arrays.fill(players, null);
        session = null;
        ticket = 0;
    }
    private void send(Pad p, boolean connected) {
        session.gamepad(ticket, p.slot, connected, p.buttons | p.hat, p.lt, p.rt, p.lx, p.ly, p.rx, p.ry);
    }
    private Pad find(InputDevice device) {
        if (session == null || device == null || device.isVirtual() ||
                !(device.supportsSource(InputDevice.SOURCE_GAMEPAD) ||
                  device.supportsSource(InputDevice.SOURCE_JOYSTICK))) return null;
        for (Pad p : players) if (p != null && p.id == device.getId()) return p;
        for (int i = 0; i < players.length; ++i)
            if (players[i] == null) return players[i] = new Pad(device, i);
        return null;
    }
    @Override public void run() {
        if (session == null || session.isClosed()) { clear(); return; }
        for (Pad p : players) if (p != null) {
            InputDevice d = InputDevice.getDevice(p.id);
            if (d == null || !p.descriptor.equals(d.getDescriptor())) {
                send(p, false);
                players[p.slot] = null;
            }
        }
        for (int id : InputDevice.getDeviceIds()) find(InputDevice.getDevice(id));
        for (Pad p : players) if (p != null) send(p, true);
        main.postDelayed(this, 150);
    }
    static int button(int code) {
        return switch (code) {
            case KeyEvent.KEYCODE_DPAD_UP -> 1;
            case KeyEvent.KEYCODE_DPAD_DOWN -> 2;
            case KeyEvent.KEYCODE_DPAD_LEFT -> 4;
            case KeyEvent.KEYCODE_DPAD_RIGHT -> 8;
            case KeyEvent.KEYCODE_BUTTON_START -> 16;
            case KeyEvent.KEYCODE_BUTTON_SELECT -> 32;
            case KeyEvent.KEYCODE_BUTTON_THUMBL -> 64;
            case KeyEvent.KEYCODE_BUTTON_THUMBR -> 128;
            case KeyEvent.KEYCODE_BUTTON_L1 -> 256;
            case KeyEvent.KEYCODE_BUTTON_R1 -> 512;
            case KeyEvent.KEYCODE_BUTTON_MODE -> 1024;
            case KeyEvent.KEYCODE_BUTTON_A -> 4096;
            case KeyEvent.KEYCODE_BUTTON_B -> 8192;
            case KeyEvent.KEYCODE_BUTTON_X -> 16384;
            case KeyEvent.KEYCODE_BUTTON_Y -> 32768;
            default -> 0;
        };
    }
    boolean key(KeyEvent event) {
        if (session == null || (event.getAction() != KeyEvent.ACTION_DOWN &&
                event.getAction() != KeyEvent.ACTION_UP)) return false;
        int code = event.getKeyCode(), mask = button(code);
        if (mask == 0 && code != KeyEvent.KEYCODE_BUTTON_L2 && code != KeyEvent.KEYCODE_BUTTON_R2) return false;
        Pad p = find(event.getDevice());
        if (p == null) return false;
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
        if (code == KeyEvent.KEYCODE_BUTTON_L2) p.lt = down ? 255 : 0;
        else if (code == KeyEvent.KEYCODE_BUTTON_R2) p.rt = down ? 255 : 0;
        else if (down) p.buttons |= mask;
        else p.buttons &= ~mask;
        if (event.getRepeatCount() == 0) send(p, true);
        return true;
    }
    static int stick(float value, float flat) {
        if (!Float.isFinite(value) || Math.abs(value) <= flat) return 0;
        return Math.round(Math.max(-1f, Math.min(value, 1f)) * 32767);
    }
    private static int axis(MotionEvent event, int axis) {
        InputDevice.MotionRange range = event.getDevice().getMotionRange(axis, event.getSource());
        return stick(event.getAxisValue(axis), range == null ? 0 : range.getFlat());
    }
    private static int trigger(MotionEvent event, int primary, int fallback, int previous) {
        InputDevice d = event.getDevice();
        int axis = d.getMotionRange(primary) != null ? primary : fallback;
        InputDevice.MotionRange range = d.getMotionRange(axis);
        if (range == null || range.getRange() <= 0) return previous;
        float value = (event.getAxisValue(axis) - range.getMin()) / range.getRange();
        return Math.round(Math.max(0, Math.min(1, value)) * 255);
    }
    boolean motion(MotionEvent e) {
        if (session == null || !e.isFromSource(InputDevice.SOURCE_JOYSTICK) ||
                e.getActionMasked() != MotionEvent.ACTION_MOVE) return false;
        Pad p = find(e.getDevice());
        if (p == null) return false;
        p.lx = axis(e, MotionEvent.AXIS_X);
        p.ly = -axis(e, MotionEvent.AXIS_Y);
        boolean z = e.getDevice().getMotionRange(MotionEvent.AXIS_Z) != null;
        p.rx = axis(e, z ? MotionEvent.AXIS_Z : MotionEvent.AXIS_RX);
        p.ry = -axis(e, z ? MotionEvent.AXIS_RZ : MotionEvent.AXIS_RY);
        p.lt = trigger(e, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE, p.lt);
        p.rt = trigger(e, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS, p.rt);
        int x = axis(e, MotionEvent.AXIS_HAT_X), y = axis(e, MotionEvent.AXIS_HAT_Y);
        p.hat = (x < 0 ? 4 : x > 0 ? 8 : 0) | (y < 0 ? 1 : y > 0 ? 2 : 0);
        send(p, true);
        return true;
    }
}
