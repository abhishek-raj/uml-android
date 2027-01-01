package dev.rajab.umlapp;

/** Limit cold-cache penalties during sustained pressure or a noisy threshold. */
final class MemoryPressure {
    private int requests;
    private long earliest;

    boolean shouldTrim(long now, long available, long threshold, boolean low) {
        long margin = available - threshold;
        if (!low && margin > (384L << 20)) requests = 0;
        if (now < earliest || requests >= 3) return false;
        // Only retry if Android still reports low memory, not just a narrow margin.
        return low || (requests == 0 && margin < (128L << 20));
    }

    void requested(long now) {
        requests++;
        earliest = now + 30000;
    }
}
