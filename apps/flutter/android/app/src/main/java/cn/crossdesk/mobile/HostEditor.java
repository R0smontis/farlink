package cn.crossdesk.mobile;

import android.accessibilityservice.InputMethod;
import android.os.SystemClock;
import android.text.InputType;
import android.view.InputDevice;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.inputmethod.EditorInfo;

/** API 33+. Use the current IME connection, without retrieving text, accessibility
 * nodes, clipboard data or changing the user's selected keyboard. */
final class HostEditor {
    private HostEditor() {}

    static InputMethod create(HostInputService service) {
        return new InputMethod(service) {
            @Override public void onStartInput(EditorInfo info, boolean restarting) {
                super.onStartInput(info, restarting);
                service.editorChanged(allowed(service, info) && info.inputType != InputType.TYPE_NULL);
            }

            @Override public void onFinishInput() {
                service.editorChanged(false);
                super.onFinishInput();
            }
        };
    }

    private static boolean allowed(HostInputService service, EditorInfo editor) {
        return editor != null && !HostTargetInput.protectedPackage(service.getPackageName(),
                editor.packageName) && !sensitive(editor.inputType);
    }

    static boolean sensitive(int type) {
        int variation = type & InputType.TYPE_MASK_VARIATION;
        return switch (type & InputType.TYPE_MASK_CLASS) {
            case InputType.TYPE_CLASS_NUMBER -> variation == InputType.TYPE_NUMBER_VARIATION_PASSWORD;
            case InputType.TYPE_CLASS_TEXT -> variation == InputType.TYPE_TEXT_VARIATION_PASSWORD
                    || variation == InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD
                    || variation == InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD;
            default -> false;
        };
    }

    static String printable(int vk, boolean shift) {
        if (vk >= 0x41 && vk <= 0x5a)
            return Character.toString((char)(shift ? vk : vk + 32));
        if (vk >= 0x30 && vk <= 0x39)
            return Character.toString((shift ? ")!@#$%^&*(" : "0123456789").charAt(vk - 0x30));
        if (vk >= 0x60 && vk <= 0x69) return Integer.toString(vk - 0x60);
        return switch (vk) {
            case 0x20 -> " ";
            case 0xba -> shift ? ":" : ";";
            case 0xbb -> shift ? "+" : "=";
            case 0xbc -> shift ? "<" : ",";
            case 0xbd -> shift ? "_" : "-";
            case 0xbe -> shift ? ">" : ".";
            case 0xbf -> shift ? "?" : "/";
            case 0xc0 -> shift ? "~" : "\u0060";
            case 0xdb -> shift ? "{" : "[";
            case 0xdc -> shift ? "|" : "\\";
            case 0xdd -> shift ? "}" : "]";
            case 0xde -> shift ? "\"" : "'";
            case 0x6a -> "*";
            case 0x6b -> "+";
            case 0x6d -> "-";
            case 0x6e -> ".";
            case 0x6f -> "/";
            default -> null;
        };
    }

    // Return true for a blocked editor too: do not fall through to physical input.
    static boolean deliver(HostInputService service, HostInputSession session, int vk, String text) {
        try {
            InputMethod method = service.getInputMethod();
            if (method == null || !method.getCurrentInputStarted()) return false;
            EditorInfo editor = method.getCurrentInputEditorInfo();
            if (!allowed(service, editor)) return true;
            InputMethod.AccessibilityInputConnection input = method.getCurrentInputConnection();
            if (input == null || editor.inputType == InputType.TYPE_NULL) return false;
            if (text != null) {
                input.commitText(text, 1, null);
                return true;
            }
            if (session.shortcut()) {
                // No system chords, clipboard commands or implicit typing of the shortcut letter.
                if (vk == 0x41 && (session.held(0x11) || session.held(0xa2) || session.held(0xa3)))
                    input.performContextMenuAction(android.R.id.selectAll);
                return true;
            }
            String character = printable(vk, session.shift());
            if (character != null) {
                input.commitText(character, 1, null);
                return true;
            }
            int code = HostTargetInput.keyCode(vk);
            if (code == KeyEvent.KEYCODE_UNKNOWN || code == KeyEvent.KEYCODE_SHIFT_LEFT
                    || code == KeyEvent.KEYCODE_SHIFT_RIGHT) return true;
            int action = editor.imeOptions & EditorInfo.IME_MASK_ACTION;
            if (code == KeyEvent.KEYCODE_ENTER && !session.shift()
                    && (editor.imeOptions & EditorInfo.IME_FLAG_NO_ENTER_ACTION) == 0
                    && action >= EditorInfo.IME_ACTION_GO && action <= EditorInfo.IME_ACTION_PREVIOUS) {
                input.performEditorAction(action);
                return true;
            }
            long now = SystemClock.uptimeMillis();
            KeyEvent press = new KeyEvent(now, now, KeyEvent.ACTION_DOWN, code, 0,
                    session.shift() ? KeyEvent.META_SHIFT_ON : 0, KeyCharacterMap.VIRTUAL_KEYBOARD, 0,
                    KeyEvent.FLAG_SOFT_KEYBOARD | KeyEvent.FLAG_KEEP_TOUCH_MODE, InputDevice.SOURCE_KEYBOARD);
            input.sendKeyEvent(press);
            input.sendKeyEvent(KeyEvent.changeAction(press, KeyEvent.ACTION_UP));
            return true;
        } catch (RuntimeException editorChanged) {
            return true; // Never retry in another application.
        }
    }
}
