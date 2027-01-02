package top.ozaoza.remoe.rtc

/**
 * One snapshot of what the receiving side is doing, for the on-screen performance panel.
 *
 * Everything here is a **rate over the last sampling interval** (the session polls `getStats` once a
 * second), not a lifetime average — that is what makes the panel show "what is happening now".
 *
 * [codec] and [decodeMs] were added in 0.7.14 at the user's request: the panel used to say how much
 * was arriving but nothing about *what* was arriving or how long it took to decode, which is exactly
 * the pair of numbers you want when a codec choice or a hardware/software decoder swap is in doubt.
 */
data class RtcPerformanceStats(
    val fps: Double = 0.0,
    val bitrateMbps: Double = 0.0,
    val dataRateKBps: Double = 0.0,
    val lossEvents: Long = 0,
    /** The codec actually negotiated, with the `video/` mime prefix removed (e.g. `AV1`). */
    val codec: String = "",
    /** Average time the decoder spent on one frame, in milliseconds, over the last interval. */
    val decodeMs: Double = 0.0,
    /**
     * Average time the **host** spent encoding one frame, in milliseconds — host telemetry.
     *
     * Null means "the Host did not tell us", which covers two cases the UI reports the same way but
     * that are worth telling apart in the log: the Host is older than 0.8.7 and has no such field, or
     * it is newer and we have not subscribed ([RtcSession.setEncodeStatsEnabled]).
     */
    val encodeMs: Double? = null,
    /** Direct HDR decode has no WebRTC packet-loss or decoder-time counters. */
    val hdr10: Boolean = false,
)

internal class RtcPerformanceStatsCalculator {
    private data class Sample(
        val timestampNanos: Long,
        val bytesReceived: Long,
        val framesDecoded: Long,
        val packetsLost: Long,
        val totalDecodeTimeSeconds: Double,
    )

    private var previous: Sample? = null

    @Synchronized
    fun reset() {
        previous = null
    }

    /**
     * Turns two consecutive cumulative samples into rates.
     *
     * Returns null for the first sample (there is nothing to subtract from) — the caller just waits
     * for the next tick.
     *
     * ★ [totalDecodeTimeSeconds] is a **cumulative** counter, exactly like `bytesReceived`: it must be
     * differenced, never divided by the frame count directly. Using the lifetime ratio would show the
     * average since the session started, which stops moving as the session gets long — the opposite of
     * what a "current latency" readout is for.
     */
    @Synchronized
    fun update(
        timestampNanos: Long,
        bytesReceived: Long,
        framesDecoded: Long,
        packetsLost: Long,
        totalDecodeTimeSeconds: Double = 0.0,
        codec: String = "",
    ): RtcPerformanceStats? {
        val current = Sample(
            timestampNanos = timestampNanos,
            bytesReceived = bytesReceived.coerceAtLeast(0),
            framesDecoded = framesDecoded.coerceAtLeast(0),
            packetsLost = packetsLost.coerceAtLeast(0),
            totalDecodeTimeSeconds = totalDecodeTimeSeconds.coerceAtLeast(0.0),
        )
        val last = previous
        previous = current
        if (last == null || current.timestampNanos <= last.timestampNanos) return null

        val elapsedSeconds = (current.timestampNanos - last.timestampNanos) / 1_000_000_000.0
        val receivedBytes = (current.bytesReceived - last.bytesReceived).coerceAtLeast(0)
        val decodedFrames = (current.framesDecoded - last.framesDecoded).coerceAtLeast(0)
        val decodeSeconds = (current.totalDecodeTimeSeconds - last.totalDecodeTimeSeconds)
            .coerceAtLeast(0.0)
        return RtcPerformanceStats(
            fps = decodedFrames / elapsedSeconds,
            bitrateMbps = receivedBytes * 8.0 / elapsedSeconds / 1_000_000.0,
            dataRateKBps = receivedBytes / elapsedSeconds / 1_000.0,
            lossEvents = (current.packetsLost - last.packetsLost).coerceAtLeast(0),
            codec = codec,
            // Per frame, not per second: "how long does one frame take to decode" is the question the
            // readout answers, and it stays comparable across frame rates.
            decodeMs = if (decodedFrames > 0) decodeSeconds / decodedFrames * 1000.0 else 0.0,
        )
    }
}
