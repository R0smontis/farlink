// SPDX-License-Identifier: GPL-3.0-only
package cn.crossdesk.mobile;

import static org.junit.Assert.assertEquals;
import android.view.KeyEvent;
import org.junit.Test;

public final class PhysicalGamepadsTest {
    @Test public void buttonsUseXinputPositionsWithoutStealingKeyboardKeys() {
        assertEquals(0x1000, PhysicalGamepads.button(KeyEvent.KEYCODE_BUTTON_A));
        assertEquals(0x8000, PhysicalGamepads.button(KeyEvent.KEYCODE_BUTTON_Y));
        assertEquals(0x0100, PhysicalGamepads.button(KeyEvent.KEYCODE_BUTTON_L1));
        assertEquals(0x0008, PhysicalGamepads.button(KeyEvent.KEYCODE_DPAD_RIGHT));
        assertEquals(0, PhysicalGamepads.button(KeyEvent.KEYCODE_BACK));
        assertEquals(0, PhysicalGamepads.button(KeyEvent.KEYCODE_A));
    }

    @Test public void centerNoiseAndOutOfRangeAxesAreBounded() {
        assertEquals(0, PhysicalGamepads.stick(.03f, .05f));
        assertEquals(0, PhysicalGamepads.stick(Float.NaN, 0));
        assertEquals(32767, PhysicalGamepads.stick(1.02f, .05f));
        assertEquals(-32767, PhysicalGamepads.stick(-1.01f, .05f));
    }
}
