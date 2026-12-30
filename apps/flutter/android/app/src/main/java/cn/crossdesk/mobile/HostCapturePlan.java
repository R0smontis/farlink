package cn.crossdesk.mobile;

/** Physical pixels, independent of Android's density and orientation. */
final class HostCapturePlan {
    interface Encoder {
        boolean supports(int width, int height, int fps);
    }

    final int width, height, fps;

    private HostCapturePlan(int width, int height, int fps) {
        this.width = width;
        this.height = height;
        this.fps = fps;
    }

    private static HostCapturePlan fit(int w, int h, int longest, int shortest, int fps) {
        double scale = Math.min(1.0, Math.min((double) longest / Math.max(w, h),
                (double) shortest / Math.min(w, h)));
        int width = Math.max(2, Math.min(w / 2, (int) Math.round(w * scale / 2)) * 2);
        int height = Math.max(2, Math.min(h / 2, (int) Math.round(h * scale / 2)) * 2);
        return new HostCapturePlan(width, height, fps);
    }

    // Keep the requested pixel tier before trying lower resolutions. Surface
    // encoding uses the highest eligible rate at that size, including 90 Hz.
    static HostCapturePlan bound(int w, int h, int width, int height) {
        if (width <= 0 || height <= 0) return new HostCapturePlan(w, h, 0);
        return fit(w, h, Math.max(width, height), Math.min(width, height), 0);
    }

    static HostCapturePlan surface(int w, int h, int quality, int requestedFps, Encoder codec) {
        for (int tier = quality; tier >= 0; --tier) {
            int previous = 0;
            for (int fps : new int[]{Math.min(requestedFps, 120), 120, 90, 60, 30}) {
                if (fps > requestedFps || fps == previous || fps < 15) continue;
                previous = fps;
                HostCapturePlan plan = tier(w, h, tier, fps);
                if (codec.supports(plan.width, plan.height, fps)) return plan;
            }
        }
        return null;
    }

    private static HostCapturePlan tier(int w, int h, int tier, int fps) {
        return switch (tier) {
            case 2 -> fit(w, h, 3840, 2160, fps);
            case 1 -> fit(w, h, 2560, 1080, fps);
            default -> fit(w, h, 1920, 720, fps);
        };
    }

    static HostCapturePlan select(int w, int h, int quality, int requestedFps, Encoder codec) {
        // Quality is the controller's existing low / medium / high wire setting.
        // Do not limit a tall phone to the long edge of a 16:9 monitor.
        for (int fps = requestedFps >= 60 ? 60 : 30; fps >= 30; fps -= 30) {
            for (int tier = quality; tier >= 0; --tier) {
                HostCapturePlan plan = tier(w, h, tier, fps);
                if (codec.supports(plan.width, plan.height, fps)) return plan;
            }
        }
        // Unknown or software-only encoders keep the previous capture budget.
        return compatibility(w, h, quality);
    }

    static HostCapturePlan compatibility(int w, int h, int quality) {
        return fit(w, h, 1920, quality == 0 ? 720 : 1080, 30);
    }

    // Hold the reduced budget for a sustained healthy interval so the
    // allocation cost of restarting a large encoder cannot cause oscillation.
    static final class Pressure {
        private long lastPressure = -1;
        boolean limited() { return lastPressure >= 0; }
        boolean sample(boolean stressed, long now) {
            boolean wasLimited = limited();
            if (stressed) lastPressure = now;
            else if (wasLimited && now - lastPressure >= 30000) lastPressure = -1;
            return limited() != wasLimited;
        }
    }

    // Coalesce FIRs only until the codec actually outputs a sync frame.
    // A request repeated during codec latency must not schedule another IDR
    // after the first one has already satisfied it.
    static final class SyncRequests {
        private long next, outstandingSince = -1;
        private boolean pending;
        boolean take(long now, boolean request, boolean received) {
            if (received) {
                pending = false;
                outstandingSince = -1;
            }
            pending |= request;
            if (!pending || now < next) return false;
            pending = false;
            next = now + 100;
            if (outstandingSince < 0) outstandingSince = now;
            return true;
        }

        boolean timedOut(long now) {
            return outstandingSince >= 0 && now - outstandingSince >= 1000;
        }
    }

    // An idle screen may have no new frames. Only attempt to recover a
    // post-start stall after local input activity or a pressure incident.
    static final class Recovery {
        enum Action { NONE, SYNC, RESTART }
        private long lastOutput = -1, requested = -1, retryAfter;
        void output(long now) { lastOutput = now; requested = -1; }
        Action check(long now, boolean demand) {
            if (lastOutput < 0 || now < retryAfter || now - lastOutput < 2500) return Action.NONE;
            if (requested < 0) {
                if (!demand) return Action.NONE;
                requested = now;
                return Action.SYNC;
            }
            if (now - requested < 2000) return Action.NONE;
            requested = lastOutput = -1;
            retryAfter = now + 30000;
            return Action.RESTART;
        }
    }

    // An exact divisor of the active scan rate can be paced by the
    // display itself, e.g. 60 on a 120 Hz tablet. 90 on 120 still needs
    // the encoder cap. Avoid two independent droppers at the same rate.
    boolean mirrorPaces(float panelHz, float modeHz) {
        if (fps + 1 >= panelHz) return true;
        return modeHz > 0 && Math.abs(modeHz - Math.round(modeHz / fps) * fps) <= 1;
    }

    // Some vendors report the requested mirror mode but deliver at the
    // panel's native rate. Verify a sustained surplus, not an output burst.
    static final class MirrorRate {
        private long startUs;
        private int intervals;

        boolean exceeds(int fps, long ptsUs) {
            if (startUs == 0 || ptsUs <= startUs || ptsUs - startUs > 1_000_000L) {
                startUs = ptsUs;
                intervals = 0;
                return false;
            }
            ++intervals;
            long elapsed = ptsUs - startUs;
            if (elapsed < 500_000L) return false;
            boolean tooFast = intervals * 1_000_000L > fps * elapsed * 1.10;
            startUs = ptsUs;
            intervals = 0;
            return tooFast;
        }
    }

    // Handler deadlines use uptime milliseconds. Carry the fraction forward
    // instead of adding 16/33 ms after every callback and accumulating jitter.
    static long nextDeadlineUs(long previous, long nowMs, int fps) {
        long now = nowMs * 1000;
        long period = 1_000_000L / fps;
        return (previous == 0 || now - previous >= period ? now : previous) + period;
    }
}
