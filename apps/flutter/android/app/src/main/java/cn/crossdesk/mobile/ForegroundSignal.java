package cn.crossdesk.mobile;

// Main-thread policy. A network can be the default while Android still
// blocks this UID. Never use public Internet validation to gate a LAN server.
final class ForegroundSignal {
    private Object network;
    private boolean blocked, lost;
    private long lastHint = -1;

    void reset() {
        network = null;
        lost = blocked = false;
        lastHint = -1;
    }

    void initiallyOffline() { lost = true; }

    boolean available(Object next) {
        if (next.equals(network)) return false;
        network = next;
        blocked = lost = false;
        lastHint = -1;
        return true;
    }

    boolean lost(Object old) {
        if (!old.equals(network)) return false;
        network = null;
        lost = true;
        return true;
    }

    boolean blocked(Object forNetwork, boolean value) {
        if (!forNetwork.equals(network) || blocked == value) return false;
        blocked = value;
        if (!value) lastHint = -1;
        return true;
    }

    boolean waiting() { return blocked || lost; }

    // Join readiness is always evaluated, even when duplicate transport
    // hints from onStart, the network callback and a click are coalesced.
    boolean takeHint(long elapsedMillis) {
        if (waiting() || (lastHint >= 0 && elapsedMillis - lastHint < 750)) return false;
        lastHint = elapsedMillis;
        return true;
    }

    static boolean canResumeIdentity(boolean started, boolean foreground,
            boolean configured, boolean hosting, boolean rejected, boolean explicit) {
        return started && foreground && configured && !hosting && (!rejected || explicit);
    }

    static boolean canJoin(boolean ready, boolean direct, boolean joining,
            boolean waiting, boolean online) {
        return !ready && !direct && !joining && !waiting && online;
    }
}
