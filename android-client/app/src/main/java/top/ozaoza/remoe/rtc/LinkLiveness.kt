package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.ClockSyncRequest
import top.ozaoza.remoe.protocol.ClockSyncResponse

/** Per-stream CCLK watchdog. No dependency on an active stats overlay or moving desktop. */
internal class LinkLiveness {
    private var confirmed = false
    private var lastInbound = 0L
    private var lastTick: Long? = null
    private var unanswered = 0
    private val outstanding = ArrayDeque<ClockSyncRequest>()

    @Synchronized
    fun received(now: Long) {
        lastInbound = maxOf(lastInbound, now)
        unanswered = 0
    }

    @Synchronized
    fun reply(response: ClockSyncResponse, now: Long): Boolean {
        val request = ClockSyncRequest(response.sequence, response.clientSendUs)
        if (!outstanding.remove(request)) return false
        received(now)
        if (confirmed || response.sequence != HELLO) return false
        confirmed = true
        return true
    }
    @Synchronized
    fun quiet(now: Long, lastFrame: Long): Boolean =
        confirmed && unanswered >= 3 && now - maxOf(lastInbound, lastFrame) >= 2500L

    @Synchronized
    fun due(now: Long, wifi: Boolean): Boolean =
        lastTick?.let { now - it >= (if (wifi) 500L else 1000L) } ?: true


    @Synchronized
    fun request(now: Long): ClockSyncRequest {
        val previous = lastTick
        // A sleeping phone or stalled scheduler did not actually send probes during the gap.
        if (previous != null && now - previous > 2_500L) unanswered = 0
        lastTick = now
        return ClockSyncRequest(if (confirmed) ARM else HELLO, now.toULong() * 1000uL)
    }

    @Synchronized
    fun sent(request: ClockSyncRequest) {
        if (outstanding.size == 8) outstanding.removeFirst()
        outstanding.addLast(request)
        if (confirmed && unanswered < 5) unanswered++
    }

    @Synchronized
    fun silent(now: Long, lastFrame: Long, switchedAt: Long? = null): Boolean {
        if (!confirmed || lastTick?.let { now - it in 0L..2500L } != true) return false
        val inbound = maxOf(lastInbound, lastFrame)
        if (unanswered >= 5 && now - inbound >= 5000L) return true
        return switchedAt != null && now - switchedAt in 2500L..8000L &&
            inbound <= switchedAt && unanswered >= 3
    }

    companion object {
        // PairedLinkLiveness: non-consecutive tags, never change the CCLK reserved field.
        const val HELLO = 0x524D4801u
        const val ARM = 0x524D48F1u
    }
}
