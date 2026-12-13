package cn.crossdesk.mobile;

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
