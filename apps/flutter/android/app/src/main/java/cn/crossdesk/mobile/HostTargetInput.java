package cn.crossdesk.mobile;

import android.content.Context;
import android.content.pm.PackageManager;
import android.hardware.input.InputManager;
import android.os.Process;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import java.lang.reflect.Method;
import java.util.Arrays;
import java.util.Locale;

/**
 * Optional shell input for an approved connection. Only use Android's
 * UID-targeted overload: events queued across an app switch must not be
 * delivered to a different app or a system prompt.
 */
final class HostTargetInput {
    private final InputManager manager;
    private final Method inject;
    private final long[] keys = new long[256];
    private int uid = -1;

    HostTargetInput(Context shell) throws ReflectiveOperationException {
        manager = shell.getSystemService(InputManager.class);
        inject = InputManager.class.getMethod("injectInputEvent", InputEvent.class, int.class, int.class);
    }

    // Only applies to UID-scoped physical keys, never to touch gestures.
    static boolean protectedPackage(String owner, CharSequence packageName) {
        if (packageName == null || packageName.length() == 0) return true;
        String pkg = packageName.toString().toLowerCase(Locale.ROOT);
        return owner.contentEquals(packageName) || pkg.equals("cn.farlink.farlink_app")
                || pkg.equals("cn.farlink.surfacepreview") || pkg.contains("shizuku")
                || pkg.equals("android") || pkg.endsWith(".systemui")
                || pkg.endsWith(".settings") || pkg.endsWith(".permissioncontroller")
                || pkg.endsWith(".packageinstaller") || pkg.endsWith(".securitycenter")
                || pkg.endsWith(".keyguard") || pkg.endsWith(".keychain")
                || pkg.endsWith(".intentresolver") || pkg.contains("mediaprojection")
                || pkg.contains("credential") || pkg.contains("biometric");
    }

    boolean target(Context shell, int owner, String name) {
        if (name == null || name.isEmpty() || shell.checkSelfPermission("android.permission.INJECT_EVENTS")
                != PackageManager.PERMISSION_GRANTED) return false;
        try {
            int app = shell.getPackageManager().getPackageUid(name, 0);
            if (app == owner || app < Process.FIRST_APPLICATION_UID || app > Process.LAST_APPLICATION_UID)
                return false;
            uid = app;
            return true;
        } catch (PackageManager.NameNotFoundException | RuntimeException unavailable) {
            return false;
        }
    }

    private boolean send(InputEvent event) {
        if (uid < 0) return false;
        try {
            return Boolean.TRUE.equals(inject.invoke(manager, event, 0, uid));
        } catch (ReflectiveOperationException | RuntimeException denied) {
            return false;
        }
    }

    // Allow basic physical typing and editing only. System navigation stays
    // on the existing local accessibility policy. No power or system chords.
    static int keyCode(int vk) {
        if (vk >= 0x41 && vk <= 0x5a) return KeyEvent.KEYCODE_A + vk - 0x41;
        if (vk >= 0x30 && vk <= 0x39) return KeyEvent.KEYCODE_0 + vk - 0x30;
        if (vk >= 0x60 && vk <= 0x69) return KeyEvent.KEYCODE_NUMPAD_0 + vk - 0x60;
        return switch (vk) {
            case 0x08 -> KeyEvent.KEYCODE_DEL;
            case 0x0d -> KeyEvent.KEYCODE_ENTER;
            case 0x20 -> KeyEvent.KEYCODE_SPACE;
            case 0x25 -> KeyEvent.KEYCODE_DPAD_LEFT;
            case 0x26 -> KeyEvent.KEYCODE_DPAD_UP;
            case 0x27 -> KeyEvent.KEYCODE_DPAD_RIGHT;
            case 0x28 -> KeyEvent.KEYCODE_DPAD_DOWN;
            case 0x2e -> KeyEvent.KEYCODE_FORWARD_DEL;
            case 0xba -> KeyEvent.KEYCODE_SEMICOLON;
            case 0xbb -> KeyEvent.KEYCODE_EQUALS;
            case 0xbc -> KeyEvent.KEYCODE_COMMA;
            case 0xbd -> KeyEvent.KEYCODE_MINUS;
            case 0xbe -> KeyEvent.KEYCODE_PERIOD;
            case 0xbf -> KeyEvent.KEYCODE_SLASH;
            case 0xc0 -> KeyEvent.KEYCODE_GRAVE;
            case 0xdb -> KeyEvent.KEYCODE_LEFT_BRACKET;
            case 0xdc -> KeyEvent.KEYCODE_BACKSLASH;
            case 0xdd -> KeyEvent.KEYCODE_RIGHT_BRACKET;
            case 0xde -> KeyEvent.KEYCODE_APOSTROPHE;
            case 0x6a -> KeyEvent.KEYCODE_NUMPAD_MULTIPLY;
            case 0x6b -> KeyEvent.KEYCODE_NUMPAD_ADD;
            case 0x6d -> KeyEvent.KEYCODE_NUMPAD_SUBTRACT;
            case 0x6e -> KeyEvent.KEYCODE_NUMPAD_DOT;
            case 0x6f -> KeyEvent.KEYCODE_NUMPAD_DIVIDE;
            case 0x10, 0xa0 -> KeyEvent.KEYCODE_SHIFT_LEFT;
            case 0xa1 -> KeyEvent.KEYCODE_SHIFT_RIGHT;
            default -> KeyEvent.KEYCODE_UNKNOWN;
        };
    }

    boolean key(int vk, boolean down, boolean cancel) {
        int code = keyCode(vk);
        if (code == KeyEvent.KEYCODE_UNKNOWN || down == (keys[vk] != 0)) return false;
        long now = SystemClock.uptimeMillis();
        long start = down ? now : keys[vk];
        keys[vk] = down ? now : 0;
        int meta = (keys[0x10] | keys[0xa0] | keys[0xa1]) == 0 ? 0 : KeyEvent.META_SHIFT_ON;
        boolean sent = send(new KeyEvent(start, now, down ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP,
                code, 0, meta, KeyCharacterMap.VIRTUAL_KEYBOARD, 0,
                cancel ? KeyEvent.FLAG_CANCELED : 0, InputDevice.SOURCE_KEYBOARD));
        if (!sent) keys[vk] = 0;
        return sent;
    }

    void cancel() {
        for (int vk = 0; vk < keys.length; ++vk) if (keys[vk] != 0) key(vk, false, true);
        Arrays.fill(keys, 0);
    }

    void clear() {
        cancel();
        uid = -1;
    }
}
