package cn.crossdesk.mobile;

import java.util.HashMap;
import java.util.List;
import java.util.Map;
import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class DisplayInviteTest {
    @Test public void panelModeRetainsPixelsAndRejectsInvalidTimings() {
        assertTrue(FarlinkMobilePlugin.VirtualDisplays.nativeMode(List.of(3200, 1440, 120)));
        assertTrue(FarlinkMobilePlugin.VirtualDisplays.nativeMode(List.of(3200, 2136, 144)));
        assertFalse(FarlinkMobilePlugin.VirtualDisplays.nativeMode(List.of(3200, 1439, 120)));
        assertFalse(FarlinkMobilePlugin.VirtualDisplays.nativeMode(List.of(10240, 4320, 120)));
        assertFalse(FarlinkMobilePlugin.VirtualDisplays.nativeMode(List.of(3200, 1440, 0)));
        assertFalse(FarlinkMobilePlugin.VirtualDisplays.nativeMode(List.of(3200.0, 1440, 120)));
    }

    @Test public void trustOnlyCannotUsePasswordsOrLan() {
        var args = new HashMap<String, Object>();
        args.put("accountTrustOnly", true);
        args.put("password", "do-not-use");
        args.put("rememberPassword", true);
        args.put("connectionMode", "auto");
        var access = new FarlinkMobilePlugin.ViewerAccess(args, false);
        assertTrue(access.accountTrustOnly);
        assertEquals("", access.password);
        assertFalse(access.remember);
        assertThrows(IllegalArgumentException.class, () -> new FarlinkMobilePlugin.ViewerAccess(args, true));
        args.put("connectionMode", "direct");
        assertThrows(IllegalArgumentException.class, () -> new FarlinkMobilePlugin.ViewerAccess(args, false));
        args.put("accountTrustOnly", "true");
        assertThrows(IllegalArgumentException.class, () -> new FarlinkMobilePlugin.ViewerAccess(args, false));
    }

    @Test public void ordinaryConnectionsKeepPasswordAndRouteOptions() {
        var args = Map.of("password", "example", "rememberPassword", true, "connectionMode", "relay");
        var access = new FarlinkMobilePlugin.ViewerAccess(args, false);
        assertFalse(access.accountTrustOnly);
        assertEquals("example", access.password);
        assertTrue(access.remember);
        assertEquals("relay", access.mode);
        assertEquals("direct", new FarlinkMobilePlugin.ViewerAccess(args, true).mode);
    }

    @Test public void forwardsOnlyAddressedInviteFieldsWithUnixSeconds() throws Exception {
        var invite = new JSONObject().put("from", "123456789").put("to", "000123456")
                .put("from_key", "12".repeat(32)).put("to_key", "34".repeat(32))
                .put("nonce", "ab".repeat(32)).put("time", 2200000000L)
                .put("generation", 3).put("signature", "not forwarded");
        assertNull(FarlinkMobilePlugin.displayInvitePayload(invite, ""));
        assertNull(FarlinkMobilePlugin.displayInvitePayload(invite, "123456789"));
        assertEquals(Map.of("from", "123456789", "to", "000123456", "from_key", "12".repeat(32),
                "to_key", "34".repeat(32), "nonce", "ab".repeat(32), "time", 2200000000L),
                FarlinkMobilePlugin.displayInvitePayload(invite, "000123456"));
    }

    private static JSONObject status(long id, boolean create, boolean accepted, String key) throws Exception {
        return new JSONObject().put("request_id", id).put("create", create)
                .put("accepted", accepted).put("display_key", key);
    }

    @Test public void invitedDisplayNeverSelectsPlaceholderOrUnownedScreen() throws Exception {
        var slots = new FarlinkMobilePlugin.DisplaySlots();
        var owned = List.of("panel");
        var row = new JSONObject().put("display_id", 0).put("display_key", "panel")
                .put("is_virtual", false);
        slots.update(new JSONObject().put("display_resolutions", new JSONArray().put(row)));
        assertTrue(slots.canSelect(0, "", false, owned));
        assertFalse(slots.canSelect(0, "", true, owned));
        assertFalse(slots.canSelect(0, "panel", true, owned));
        row.put("is_virtual", true);
        assertFalse(slots.canSelect(0, "panel", true, List.of()));
        assertTrue(slots.canSelect(0, "panel", true, owned));
        row.put("display_key", "other");
        assertFalse(slots.canSelect(0, "panel", true, owned));
    }

    @Test public void onlyMatchingCreateEmitsKeyOnce() throws Exception {
        var displays = new FarlinkMobilePlugin.VirtualDisplays();
        displays.pending = 12;
        var delta = new HashMap<String, Object>();
        assertTrue(displays.receive(status(0, true, true, "old").put("restored", true), delta));
        assertFalse(displays.receive(status(12, true, true, "old").put("restored", true), delta));
        assertFalse(displays.receive(status(11, true, true, "late"), delta));
        assertFalse(displays.receive(status(12, false, true, "old"), delta));
        assertEquals(12, displays.pending);
        assertTrue(delta.isEmpty());

        var created = status(12, true, true, "new");
        assertTrue(displays.receive(created, delta));
        assertEquals(Map.of("created_virtual_key", "new"), delta);
        assertEquals(List.of("old", "new"), displays.owned);
        assertEquals(0, displays.pending);
        delta.clear();
        assertFalse(displays.receive(created, delta));
        displays.pending = 13;
        displays.release = "new";
        assertFalse(displays.receive(status(13, false, true, "old"), delta));
        assertTrue(displays.receive(status(13, false, true, "new"), delta));
        assertTrue(delta.isEmpty());
        assertEquals(List.of("old"), displays.owned);
    }

    @Test public void failedOrAlreadyRestoredKeyCannotSelectDisplay() throws Exception {
        var displays = new FarlinkMobilePlugin.VirtualDisplays();
        var delta = new HashMap<String, Object>();
        displays.owned.add("restored");
        for (var reply : List.of(status(1, true, false, ""), status(2, true, true, ""),
                status(3, true, true, "restored"))) {
            displays.pending = reply.getLong("request_id");
            assertTrue(displays.receive(reply, delta));
            assertEquals(0, displays.pending);
            assertEquals("virtual_rejected", displays.error);
            assertTrue(delta.isEmpty());
        }
    }

    @Test public void virtualSelectionWaitsForTheSameKeyAfterTopologyChange() throws Exception {
        var slots = new FarlinkMobilePlugin.DisplaySlots();
        var mode = new JSONObject().put("display_id", 2).put("display_key", "phone")
                .put("is_virtual", true);
        var live = new JSONObject().put("display_resolutions", new JSONArray().put(mode));
        var empty = new JSONObject().put("display_resolutions", new JSONArray());
        slots.update(live);
        assertEquals(FarlinkMobilePlugin.DisplaySlots.Pin.PRESENT, slots.checkPin(2, "phone", true));
        slots.update(empty);
        slots.update(empty);
        assertEquals(FarlinkMobilePlugin.DisplaySlots.Pin.MISSING, slots.checkPin(2, "phone", true));
        assertEquals(FarlinkMobilePlugin.DisplaySlots.Pin.REPLACED, slots.checkPin(2, "phone", false));
        slots.update(live);
        assertEquals(FarlinkMobilePlugin.DisplaySlots.Pin.PRESENT, slots.checkPin(2, "phone", true));
        assertEquals(FarlinkMobilePlugin.DisplaySlots.Pin.REPLACED, slots.checkPin(2, "tablet", true));
        mode.put("is_virtual", false);
        assertEquals(FarlinkMobilePlugin.DisplaySlots.Pin.REPLACED, slots.checkPin(2, "phone", true));
    }

    @Test public void sparseSlotsStaySelectableByStreamIdAndNeverByListIndex() throws Exception {
        var displays = new FarlinkMobilePlugin.DisplaySlots();
        var bounds = new JSONArray().put("main").put(JSONObject.NULL)
                .put(new JSONObject().put("right", 0).put("bottom", 0))
                .put(new JSONObject().put("name", "third").put("right", 800).put("bottom", 600));
        var modes = new JSONArray()
                .put(new JSONObject().put("display_id", 7).put("display_key", "new").put("is_virtual", true))
                .put(new JSONObject().put("display_id", 0).put("display_key", "primary"));
        displays.update(new JSONObject().put("displays", bounds).put("display_resolutions", modes));
        assertEquals(8, displays.count);
        for (int slot = -1; slot <= 8; slot++)
            assertEquals(slot == 0 || slot == 3 || slot == 7, displays.has(slot));
        var sources = displays.sources();
        assertEquals(3, sources.size());
        assertEquals(3, sources.get(1).get("display_id"));
        assertEquals(7, sources.get(2).get("display_id"));
        assertEquals("new", sources.get(2).get("display_key"));
        assertEquals(true, sources.get(2).get("is_virtual"));

        displays.update(new JSONObject().put("display_resolutions", new JSONArray()));
        assertFalse(displays.has(7));
        assertTrue(displays.has(3));
        assertEquals(4, displays.count);
    }
}
