package top.ozaoza.remoe.rtc

/** The signaling socket carries exactly one offer/answer. It is not a roaming channel. */
internal class IceBootstrap {
    // The control channel is already open when READY is sent. Continual gathering
    // need not finish, and waiting for the peer ACK here can deadlock the handshake.
    var localReady = false
    var remoteReady = false
    @Volatile
    var acknowledgementSent = false
        private set

    // Both READY handlers call this under the session lock.
    fun takeAck(): Boolean {
        if (!localReady || !remoteReady || acknowledgementSent) return false
        acknowledgementSent = true
        return true
    }
}

/** Per-session grace period. Call under the session lock, including from the timer. */
internal class IceHandover {
    private var current: Any? = null
    private var startedMs = 0L

    fun begin(nowMs: Long): Any? {
        if (current != null) return null // duplicate notifications must not extend the deadline
        startedMs = nowMs
        return Any().also { current = it }
    }

    fun pending(nowMs: Long): Boolean = current != null && nowMs - startedMs < GRACE_MS

    fun expire(ticket: Any): Boolean {
        if (ticket !== current) return false
        clear()
        return true
    }

    fun clear() { current = null }

    companion object {
        const val GRACE_MS = 6_000L
    }
}
