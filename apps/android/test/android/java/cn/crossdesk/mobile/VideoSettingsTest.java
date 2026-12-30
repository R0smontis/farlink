package cn.crossdesk.mobile;

import android.content.Context;
import androidx.test.platform.app.InstrumentationRegistry;
import org.junit.Test;
import static org.junit.Assert.*;

public class VideoSettingsTest {
    private final RemoteVideoSettings.Values first=new RemoteVideoSettings.Values(1,30,2),second=new RemoteVideoSettings.Values(0,60,1);
    private void same(RemoteVideoSettings.Values expected,RemoteVideoSettings.Values actual){assertEquals(expected.quality,actual.quality);assertEquals(expected.frameRate,actual.frameRate);assertEquals(expected.preference,actual.preference);}

    @Test public void acknowledgementCommitsAndRejectionRollsBack(){
        RemoteVideoSettings state=new RemoteVideoSettings(1);state.setSupported(true);long id=state.begin(first);assertTrue(state.pending);same(new RemoteVideoSettings.Values(1,30,1),state.applied);
        state.receive(first,id,true);same(first,state.selection);assertFalse(state.pending);assertFalse(state.failed);state.expire(id);assertFalse(state.failed);
        id=state.begin(second);state.receive(second,id,false);same(first,state.selection);assertTrue(state.failed);state.begin(second);assertFalse(state.failed);
    }

    @Test public void timeoutLateReplyAndCapabilityLoss(){
        RemoteVideoSettings state=new RemoteVideoSettings(1);state.setSupported(true);long id=state.begin(first);state.expire(id);assertTrue(state.failed);same(new RemoteVideoSettings.Values(1,30,1),state.selection);
        state.receive(first,id,true);same(first,state.selection);assertFalse(state.failed);
        id=state.begin(second);state.setSupported(false);state.receive(second,id,true);state.expire(id);same(first,state.selection);assertFalse(state.failed);assertFalse(state.pending);
    }

    @Test public void defaultDesiredFpsDiffersFromAppliedAndCanBeRequested(){
        RemoteVideoSettings state=new RemoteVideoSettings(1);
        assertEquals(30,state.applied.frameRate);
        assertEquals(60,state.selection.frameRate);
        state.setSupported(true,false);
        long id=state.begin(state.selection);
        assertTrue(id>=0);
        assertTrue(state.pending);
        assertEquals(30,state.applied.frameRate);
    }

    @Test public void reconnectKeepsExactPresetAndDesiredFpsAcrossPeerLimits() {
        Context context = InstrumentationRegistry.getInstrumentation().getTargetContext();
        String name = "test_video_settings_reconnect";
        var settings = context.getSharedPreferences(name, Context.MODE_PRIVATE);
        settings.edit().clear().commit();
        try {
            RemoteVideoSettings state = new RemoteVideoSettings(settings);
            assertEquals(2, state.reportedPreset());
            assertEquals(60, state.requestedFps);
            state.setSupported(true, true);
            long original = state.beginSelection(0, 144);
            state.receive(state.selection, original, true);
            assertEquals(0, new RemoteVideoSettings(settings).reportedPreset());

            // HD must lower the ceiling without losing the requested cadence.
            long hd = state.beginSelection(2, null);
            state.receive(state.selection, hd, true);
            assertEquals(2, state.reportedPreset());
            assertEquals(2, settings.getInt("video_quality_preset", -1));
            assertEquals(144, settings.getInt("video_target_fps", -1));

            RemoteVideoSettings capped = new RemoteVideoSettings(settings);
            capped.setSupported(true, false);
            RemoteVideoSettings.Values target = capped.requestedTarget();
            same(new RemoteVideoSettings.Values(2, 60, 1), target);
            capped.receive(target, capped.begin(target), true);
            assertEquals(2, capped.reportedPreset());
            assertEquals(144, capped.requestedFps);
            long change = capped.beginSelection(4, null);
            capped.receive(capped.selection, change, true);
            long rejected = capped.beginSelection(null, 30);
            capped.receive(capped.selection, rejected, false);

            RemoteVideoSettings reconnected = new RemoteVideoSettings(settings);
            reconnected.setSupported(true, true);
            same(new RemoteVideoSettings.Values(0, 144, 1), reconnected.requestedTarget());
            assertEquals(4, reconnected.reportedPreset());
        } finally {
            context.deleteSharedPreferences(name);
        }
    }

    @Test public void anchoredPresetsPreserveAspectAndNeverAdapt() throws Exception {
        int[] shortEdges = {0, 0, 1440, 1080, 720};
        int[] mbps = {60, 30, 14, 8, 1};
        for (int i = 0; i < shortEdges.length; ++i) {
            var request = RemoteVideoSettings.subscription(i, 144, 7, 2400, 3840, true, false);
            assertFalse(request.getBoolean("adaptive_resolution"));
            assertEquals(shortEdges[i], request.getInt("width"));
            assertEquals(mbps[i] * 1000000, request.getInt("max_bitrate_bps"));
            assertEquals(shortEdges[i] * 8 / 5, request.getInt("height"));
            assertEquals(144, request.getInt("frame_rate"));
        }
        var small = RemoteVideoSettings.subscription(2, 120, 1, 1280, 720, false, true);
        // Do not uncap a mirror reporting its previous 720p encoder size.
        assertEquals(2560, small.getInt("width"));
        assertEquals(1440, small.getInt("height"));
    }
    @Test public void customBoundsCadenceAndRollback() throws Exception {
        RemoteVideoSettings model = new RemoteVideoSettings(1);
        model.setSupported(true, true);
        long id = model.beginSelection(4, 75, 22000000, 2560, 1440);
        var request = model.subscriptionForSelection(model.selection.frameRate, id, 1600, 3200, true, false);
        assertEquals(75, request.getInt("custom_fps"));
        assertEquals(90, request.getInt("frame_rate"));
        assertEquals(1440, request.getInt("width"));
        assertEquals(2560, request.getInt("height"));
        assertEquals(2, request.getInt("quality"));
        model.receive(model.selection, id, true);
        assertEquals(-1, model.beginSelection(1, 60, 22000000, 1, 1080));
        long reset = model.beginSelection(1, 60, 0);
        model.receive(model.selection, reset, false);
        assertEquals(2560, model.selectedWidth());
        assertEquals(1440, model.selectedHeight());
    }

    @Test public void subscriptionCapFollowsAcceptedRequestOnly() throws Exception {
        RemoteVideoSettings model = new RemoteVideoSettings(1);
        model.setSupported(true, true);
        long initial = model.beginSelection(2, 120, 33000000);
        assertEquals(33000000, model.subscriptionForSelection(120, initial, 3840, 2160, true, false)
                .getInt("max_bitrate_bps"));
        model.receive(model.selection, initial, true);
        long old = model.beginSelection(1, 90, 48000000);
        long latest = model.beginSelection(3, 60, 0);
        model.receive(model.selection, old, true);
        assertEquals(8000000, model.subscriptionForSelection(60, latest, 3840, 2160, true, false)
                .getInt("max_bitrate_bps"));
        model.receive(model.selection, latest, false);
        assertEquals(33000000, model.selectedCustomBps());
        assertEquals(2, model.selectedPreset());
        long timedOut = model.beginSelection(0, 60, 44000000);
        model.expire(timedOut);
        model.receive(model.selection, timedOut, true);
        assertEquals(33000000, model.selectedCustomBps());
        assertEquals(2, model.selectedPreset());
        assertEquals(-1, model.beginSelection(0, 60, 999999));
        assertEquals(-1, model.beginSelection(0, 60, 500000001));
        long reset = model.beginSelection(0, 120, 0);
        model.receive(model.selection, reset, true);
        assertEquals(0, model.selectedCustomBps());
    }

    @Test public void highFrameRateTiersRequirePeerCapability(){
        RemoteVideoSettings state=new RemoteVideoSettings(1);
        state.setSupported(true,false);
        assertTrue(new RemoteVideoSettings.Values(1,90,1).valid());
        assertFalse(state.supportsFrameRate(90));
        state.setSupported(true,true);
        for(int fps:new int[]{30,60,90,120,144}){
            RemoteVideoSettings.Values value=new RemoteVideoSettings.Values(1,fps,1);
            assertTrue(value.valid());
            assertTrue(state.supportsFrameRate(fps));
            long id=state.begin(value);
            assertTrue(id>=0);
            state.receive(value,id,true);
            assertEquals(fps,state.applied.frameRate);
        }
        assertEquals(144,state.maxFps());
    }

}
