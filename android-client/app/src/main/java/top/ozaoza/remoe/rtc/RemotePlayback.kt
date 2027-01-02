package top.ozaoza.remoe.rtc

/** Playback is local to this peer. Muting never changes device volume or the SDP offer. */
internal class RemotePlayback(private val initiallyMuted: Boolean) {
    @Volatile var enabled = false
        private set
    @Volatile var available = false
        private set

    fun negotiated(apply: (Boolean) -> Unit): Boolean {
        available = true
        return change(!initiallyMuted, apply)
    }

    fun change(play: Boolean, apply: (Boolean) -> Unit): Boolean {
        if (!available) return false
        if (play == enabled) return true
        if (runCatching { apply(play) }.isFailure) return false
        enabled = play
        return true
    }
}
