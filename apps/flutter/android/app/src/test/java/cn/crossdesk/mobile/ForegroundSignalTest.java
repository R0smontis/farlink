package cn.crossdesk.mobile;

import org.junit.Test;
import static org.junit.Assert.*;

public class ForegroundSignalTest {
    @Test public void backgroundLossAndUnblockAllowAnImmediateSingleRetry() {
        var policy = new ForegroundSignal();
        assertTrue(policy.available("wifi"));
        assertTrue(policy.takeHint(1000));
        assertFalse(policy.takeHint(1000));
        assertFalse(policy.takeHint(1150));
        assertTrue(policy.blocked("wifi", true));
        assertTrue(policy.waiting());
        assertFalse(policy.takeHint(1200));
        assertTrue(policy.blocked("wifi", false));
        assertTrue(policy.takeHint(1201));
        assertFalse(policy.blocked("wifi", false));
        assertFalse(policy.takeHint(1202));
        assertTrue(policy.takeHint(1951));
    }

    @Test public void defaultHandoverIgnoresStaleCallbacks() {
        var policy = new ForegroundSignal();
        assertTrue(policy.available("wifi"));
        assertTrue(policy.blocked("wifi", true));
        assertFalse(policy.available("wifi"));
        assertTrue(policy.waiting());
        assertTrue(policy.available("cell"));
        assertTrue(policy.takeHint(0));
        assertFalse(policy.lost("wifi"));
        assertFalse(policy.blocked("wifi", true));
        assertFalse(policy.waiting());
        assertTrue(policy.lost("cell"));
        assertTrue(policy.waiting());
        assertFalse(policy.blocked("cell", false));
        assertFalse(policy.takeHint(90000));
        assertTrue(policy.available("wifi"));
        assertTrue(policy.takeHint(90002));
    }

    @Test public void coldStartOfflineAndMissingNetworkCallback() {
        var policy = new ForegroundSignal();
        policy.initiallyOffline();
        assertFalse(policy.takeHint(1));
        assertTrue(policy.available("lan-without-internet"));
        assertTrue(policy.takeHint(10));
        policy.reset();
        // No callback support is not proof that networking is blocked.
        assertFalse(policy.waiting());
        assertTrue(policy.takeHint(20));
    }

    @Test public void protectedAndStoppedSessionsNeverAutoRestart() {
        assertFalse(ForegroundSignal.canResumeIdentity(false, true, true, false, false, true));
        assertFalse(ForegroundSignal.canResumeIdentity(true, false, true, false, false, true));
        assertFalse(ForegroundSignal.canResumeIdentity(true, true, false, false, false, true));
        assertFalse(ForegroundSignal.canResumeIdentity(true, true, true, true, false, true));
        assertFalse(ForegroundSignal.canResumeIdentity(true, true, true, false, true, false));
        assertTrue(ForegroundSignal.canResumeIdentity(true, true, true, false, false, false));
        assertTrue(ForegroundSignal.canResumeIdentity(true, true, true, false, true, true));
    }

    @Test public void joinRequiresOnlineIdentityAndNeverReplaysALiveOrDirectSession() {
        assertTrue(ForegroundSignal.canJoin(false, false, false, false, true));
        assertFalse(ForegroundSignal.canJoin(true, false, false, false, true));
        assertFalse(ForegroundSignal.canJoin(false, true, false, false, true));
        assertFalse(ForegroundSignal.canJoin(false, false, true, false, true));
        assertFalse(ForegroundSignal.canJoin(false, false, false, true, true));
        assertFalse(ForegroundSignal.canJoin(false, false, false, false, false));
    }
}
