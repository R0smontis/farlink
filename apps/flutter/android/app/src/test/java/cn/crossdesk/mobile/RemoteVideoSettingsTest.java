package cn.crossdesk.mobile;

import static org.junit.Assert.*;

import org.junit.Test;

public class RemoteVideoSettingsTest {
    @Test public void fiveCapsSurviveChangesToEncodedSize() throws Exception {
        int[] heights = {0, 0, 1440, 1080, 720};
        int[] mbps = {60, 30, 14, 8, 1};
        for (int preset = 0; preset < heights.length; preset++) {
            // A host can report its old 720p size while switching to a higher preset.
            var request = RemoteVideoSettings.subscription(preset, 120, 7, 1280, 720, true, false);
            assertEquals(heights[preset], request.getInt("height"));
            assertEquals(heights[preset] * 16 / 9, request.getInt("width"));
            assertEquals(mbps[preset] * 1000000, request.getInt("max_bitrate_bps"));
            assertFalse(request.getBoolean("adaptive_resolution"));
        }
        var portrait = RemoteVideoSettings.subscription(3, 60, 9, 1600, 3200, true, false);
        assertEquals(1080, portrait.getInt("width"));
        assertEquals(2160, portrait.getInt("height"));
    }

    @Test public void customRateAndPortraitBoundsSurviveAcknowledgement() throws Exception {
        var model = new RemoteVideoSettings(1);
        model.setSupported(true, true);
        long id = model.beginSelection(4, 75, 22000000, 2560, 1440);
        assertTrue(id > 0);
        var request = model.subscriptionForSelection(
                model.selection.frameRate, id, 1600, 3200, true, false);
        assertEquals(75, request.getInt("custom_fps"));
        assertEquals(90, request.getInt("frame_rate"));
        assertEquals(1440, request.getInt("width"));
        assertEquals(2560, request.getInt("height"));
        assertEquals(2, request.getInt("quality"));
        assertEquals(22000000, request.getInt("max_bitrate_bps"));
        model.receive(new RemoteVideoSettings.Values(2, 90, 1).status(id, true));
        assertFalse(model.pending);
        assertEquals(75, model.requestedFps);
        assertEquals(2560, model.selectedWidth());
        assertEquals(1440, model.selectedHeight());
        assertEquals(22000000, model.selectedCustomBps());
    }

    @Test public void rejectionAndExpiryRestoreTheLastAcknowledgedSelection() {
        var model = new RemoteVideoSettings(1);
        model.setSupported(true, true);
        long id = model.beginSelection(1, 120, 24000000, 1920, 1080);
        model.receive(model.selection, id, true);
        long next = model.beginSelection(2, 60);
        assertEquals(0, model.selectedWidth());
        model.receive(model.applied, next, false);
        assertTrue(model.failed);
        assertEquals(1, model.selectedPreset());
        assertEquals(1920, model.selectedWidth());
        long stale = model.beginSelection(0, 60);
        long latest = model.beginSelection(3, 90);
        model.expire(stale);
        assertTrue(model.pending);
        model.expire(latest);
        assertFalse(model.pending);
        assertEquals(24000000, model.selectedCustomBps());
        assertEquals(1080, model.selectedHeight());
        assertEquals(120, model.requestedFps);
        assertEquals(-1, model.beginSelection(2, 60, 24000000, 1919, 1080));
        assertEquals(-1, model.beginSelection(2, 60, 0, 1920, 1080));
    }
}
