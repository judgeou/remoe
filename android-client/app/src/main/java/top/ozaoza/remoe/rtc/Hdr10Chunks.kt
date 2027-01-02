package top.ozaoza.remoe.rtc

import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Reassembles one HDR10 stream on the unordered, non-retransmitted remoe-video channel. */
internal class Hdr10Chunks(
    val codecBit: Int,
    private val round: Int = 0,
    private val nanoTime: () -> Long = System::nanoTime,
) {
    data class Frame(val data: ByteArray, val timestampUs: Long, val keyFrame: Boolean)

    private class Assembly(val flags: Int, val timestampUs: Long, size: Int) {
        val data = ByteArray(size)
        val received = BooleanArray((size + CHUNK_BYTES - 1) / CHUNK_BYTES)
        var receivedCount = 0
        val complete: Boolean get() = receivedCount == received.size
    }

    private val pending = HashMap<Long, Assembly>()
    private val requiredFlags = when (codecBit) {
        1 -> FLAG_HDR
        2 -> FLAG_HDR or FLAG_HEVC
        else -> throw IllegalArgumentException("Unsupported HDR10 codec bit")
    }
    private var bufferedBytes = 0
    private var nextFrameNumber = 0L
    private var blockedSinceNs: Long? = null

    /** Returns at most one frame. Call [poll] until null to drain any newly unlocked frames. */
    @Synchronized
    fun push(bytes: ByteArray): Frame? {
        val now = nanoTime()
        verifyTimeout(now)
        require(bytes.size in (HEADER_BYTES + 1)..(HEADER_BYTES + CHUNK_BYTES)) {
            "Invalid HDR10 video chunk size"
        }
        // protocol.h: VideoChunkHeader (packed, little-endian).
        val header = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        require(header.int == MAGIC && header.short.toInt() == VERSION &&
            header.short.toInt() == HEADER_BYTES) { "Invalid HDR10 video chunk header" }
        val flags = header.int
        val sequence = header.long
        // This channel is unordered. Late packets may even use the old codec.
        if (round != 0 && (sequence ushr 32) != round.toLong()) return null
        val number = if (round == 0) sequence else sequence and 0xffff_ffffL
        val timestampUs = header.long
        val size = header.int
        val offset = header.int
        val keyFrame = (flags and FLAG_KEY) != 0
        val payloadBytes = bytes.size - HEADER_BYTES
        require((flags and FLAG_KEY.inv()) == requiredFlags) { "Invalid HDR10 video chunk flags" }
        // The wire fields are unsigned. Reject high-bit sizes, offsets and timestamps before use.
        require(number in 0L until Long.MAX_VALUE && timestampUs >= 0 &&
            size in 1..MAX_FRAME_BYTES && offset in 0 until size && offset % CHUNK_BYTES == 0 &&
            payloadBytes == minOf(CHUNK_BYTES, size - offset)) { "Invalid HDR10 video chunk fields" }
        require(number != 0L || keyFrame) { "HDR10 stream did not start with a key frame" }

        // Once emitted, a frame is never cached or emitted again.
        if (number < nextFrameNumber) return takeReady(now)
        // The stream starts at zero. Skip neither a missing frame nor a missing part of one,
        // even if a later complete key frame arrives; the caller falls back to SDR on loss.
        require(number - nextFrameNumber <= MAX_FRAMES_AHEAD) { "HDR10 frame exceeded reorder window" }
        val assembly = pending.getOrPut(number) {
            require(size <= MAX_BUFFERED_BYTES - bufferedBytes) { "HDR10 video chunk buffer limit exceeded" }
            Assembly(flags, timestampUs, size).also { bufferedBytes += size }
        }
        require(assembly.flags == flags && assembly.timestampUs == timestampUs && assembly.data.size == size) {
            "HDR10 video chunks for one frame disagree"
        }
        val index = offset / CHUNK_BYTES
        if (assembly.received[index]) {
            for (i in 0 until payloadBytes) {
                require(assembly.data[offset + i] == bytes[HEADER_BYTES + i]) {
                    "Conflicting duplicate HDR10 video chunk"
                }
            }
        } else {
            bytes.copyInto(assembly.data, offset, HEADER_BYTES, bytes.size)
            assembly.received[index] = true
            assembly.receivedCount++
        }
        return takeReady(now)
    }

    /** Drains a complete frame in sequence without waiting for another network message. */
    @Synchronized
    fun poll(): Frame? {
        val now = nanoTime()
        verifyTimeout(now)
        return takeReady(now)
    }

    /** Call from the session watchdog, so a final partial frame cannot wait indefinitely. */
    @Synchronized
    fun checkTimeout() = verifyTimeout(nanoTime())

    private fun takeReady(now: Long): Frame? {
        val assembly = pending[nextFrameNumber]
        if (assembly == null || !assembly.complete) {
            if (pending.isNotEmpty() && blockedSinceNs == null) blockedSinceNs = now
            return null
        }
        pending.remove(nextFrameNumber)
        nextFrameNumber++
        bufferedBytes -= assembly.data.size
        blockedSinceNs = if (pending.isNotEmpty() && pending[nextFrameNumber]?.complete != true) now else null
        return Frame(assembly.data, assembly.timestampUs, (assembly.flags and FLAG_KEY) != 0)
    }

    private fun verifyTimeout(now: Long) {
        val since = blockedSinceNs ?: return // An empty cache is allowed during a static screen.
        require(now - since < REORDER_TIMEOUT_NS) { "HDR10 video frame timed out waiting for chunks" }
    }

    private companion object {
        const val MAGIC = 0x4B484356 // VCHK
        const val VERSION = 11
        const val HEADER_BYTES = 36
        const val CHUNK_BYTES = 16 * 1024
        const val FLAG_KEY = 1 shl 0
        const val FLAG_HDR = 1 shl 1
        const val FLAG_HEVC = 1 shl 2
        const val MAX_FRAME_BYTES = 8 * 1024 * 1024
        const val MAX_BUFFERED_BYTES = 16 * 1024 * 1024
        const val MAX_FRAMES_AHEAD = 8L
        const val REORDER_TIMEOUT_NS = 500_000_000L
    }
}
