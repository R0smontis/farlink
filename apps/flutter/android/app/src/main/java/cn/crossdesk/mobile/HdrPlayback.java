package cn.crossdesk.mobile;

/** Only a PQ frame submitted to the current Surface proves HDR playback. */
enum HdrPlayback {
    OFF, STARTING, PRESENTING, LOST, RECOVERING;

    boolean requested() { return this != OFF; }
    boolean active() { return this == PRESENTING; }

    HdrPlayback frame(boolean pq) {
        if (!requested()) return OFF;
        if (pq) return PRESENTING;
        return active() ? LOST : this;
    }

    // Allow one subscription repair per loss, never an unbounded retry on an
    // SDR-only source. A late timeout cannot cancel a recovered display.
    HdrPlayback timeout(boolean canResubscribe) {
        if (active()) return this;
        return this == LOST && canResubscribe ? RECOVERING : OFF;
    }
}
