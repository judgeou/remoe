package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.RemoteInputEvent

/** Access under the session lock. Only absolute moves may be replaced. */
internal class PointerMoves(
    private val congested: () -> Boolean,
    private val postFrame: () -> Unit,
    private val send: (RemoteInputEvent) -> Boolean,
) {
    private var latest: RemoteInputEvent? = null
    private var scheduled = false

    fun offer(move: RemoteInputEvent): Boolean {
        if (!scheduled) {
            schedule()
            // No pending gesture: do not wait another display tick for the first move.
            if (!congested()) return send(move)
        }
        latest = move
        return true
    }

    fun onFrame() {
        scheduled = false
        if (latest == null) return
        if (!congested()) flush()
        // While dragging, keep one send slot per display tick.
        schedule()
    }

    // A click/release must not overtake its final position. The already posted
    // frame callback is still live; do not post a second one on the next move.
    fun flush(): Boolean {
        val move = latest ?: return true
        latest = null
        return send(move)
    }

    fun clear() {
        latest = null
        scheduled = false
    }

    private fun schedule() {
        scheduled = true
        postFrame()
    }
}
