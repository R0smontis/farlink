package cn.crossdesk.mobile;

import android.view.KeyEvent;
import org.junit.Test;
import static org.junit.Assert.*;

public final class HostTargetInputTest {
    @Test public void editorMappingAndProtectedFields() {
        assertEquals("a", HostEditor.printable(0x41, false));
        assertEquals("Z", HostEditor.printable(0x5a, true));
        assertEquals("7", HostEditor.printable(0x67, false));
        assertEquals("!", HostEditor.printable(0x31, true));
        assertEquals("?", HostEditor.printable(0xbf, true));
        assertEquals("\\", HostEditor.printable(0xdc, false));
        assertNull(HostEditor.printable(0x1b, false));
        for (int type : new int[]{0x81, 0x91, 0xe1, 0x12, 0x20081})
            assertTrue(HostEditor.sensitive(type));
        assertFalse(HostEditor.sensitive(1));
        HostInputSession state = new HostInputSession(28, 0);
        state.key(0xa1, true);
        assertTrue(state.shift());
        state.key(0x11, true);
        assertTrue(state.shortcut());
        state.resetInput();
        assertFalse(state.shift() || state.shortcut());
    }

    @Test public void allowOnlyBasicKeys() {
        assertEquals(KeyEvent.KEYCODE_A, HostTargetInput.keyCode(0x41));
        assertEquals(KeyEvent.KEYCODE_Z, HostTargetInput.keyCode(0x5a));
        assertEquals(KeyEvent.KEYCODE_9, HostTargetInput.keyCode(0x39));
        assertEquals(KeyEvent.KEYCODE_DEL, HostTargetInput.keyCode(8));
        assertEquals(KeyEvent.KEYCODE_DPAD_DOWN, HostTargetInput.keyCode(0x28));
        for (int vk : new int[]{-1, 0, 9, 0x11, 0x12, 0x1b, 0x24, 0x5b, 0x5f, 0x7b, 255, 256})
            assertEquals(KeyEvent.KEYCODE_UNKNOWN, HostTargetInput.keyCode(vk));
    }

    @Test public void doNotTargetAuthorizationWindows() {
        for (String pkg : new String[] {"host", "android", "com.android.systemui",
                "com.android.settings", "com.google.android.permissioncontroller",
                "com.android.packageinstaller", "com.vendor.securitycenter",
                "cn.farlink.farlink_app", "cn.farlink.surfacepreview"}) {
            assertTrue(HostTargetInput.protectedPackage("host", pkg));
        }
        assertFalse(HostTargetInput.protectedPackage("host", "com.miui.home"));
        assertFalse(HostTargetInput.protectedPackage("host", "mark.via"));
        assertTrue(HostTargetInput.protectedPackage("host", null));
        assertTrue(HostTargetInput.protectedPackage("host", "moe.shizuku.privileged.api"));
    }
}
