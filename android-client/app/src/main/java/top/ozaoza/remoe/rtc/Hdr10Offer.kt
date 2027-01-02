package top.ozaoza.remoe.rtc

import java.nio.ByteBuffer
import java.nio.ByteOrder
import top.ozaoza.remoe.protocol.Protocol

/** RHD1: zero codec means SDR. Only negotiated switch sessions use a nonzero round. */
internal data class Hdr10Offer(val codecs: Int, val width: Int, val height: Int, val round: Int = 0) {
    fun select(local: Int): Int {
        val common = local and codecs
        return when {
            common and Protocol.CODEC_BIT_AV1 != 0 -> Protocol.CODEC_BIT_AV1
            common and Protocol.CODEC_BIT_H265 != 0 -> Protocol.CODEC_BIT_H265
            else -> 0
        }
    }

    fun pauseForRecovery(): ByteArray = reply(0).also { packet ->
        // A tagged pause asks the host to re-offer, not to keep sending video.
        if (round != 0) ByteBuffer.wrap(packet).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(8, (round shl 16) or 0x8000)
    }

    fun reply(bit: Int): ByteArray {
        require(bit == 0 || (bit == select(bit) && bit.countOneBits() == 1))
        return ByteBuffer.allocate(SIZE).order(ByteOrder.LITTLE_ENDIAN).apply {
            putInt(MAGIC); putShort(Protocol.VERSION.toShort()); putShort(SIZE.toShort())
            putInt((round shl 16) or bit); putInt(if (bit == 0) 0 else width); putInt(if (bit == 0) 0 else height)
        }.array()
    }

    companion object {
        const val MAGIC = 0x31444852
        private const val SIZE = 20
        val STOP = Hdr10Offer(0, 0, 0)
        fun decode(normalized: ByteArray, tagged: Boolean = false): Hdr10Offer {
            require(normalized.size == SIZE)
            val b = ByteBuffer.wrap(normalized).order(ByteOrder.LITTLE_ENDIAN)
            require(b.int == MAGIC && b.short.toInt() == Protocol.VERSION && b.short.toInt() == SIZE)
            val word = b.int
            val result = Hdr10Offer(word and 0xffff, b.int, b.int, word ushr 16)
            require((result.round != 0) == tagged)
            if (result.codecs == 0) {
                require(result.width == 0 && result.height == 0)
                return result
            }
            require(result.codecs in 1..3 && result.width in 2..8192 && result.height in 2..8192 &&
                (result.width or result.height) and 1 == 0)
            return result
        }
    }
}

/** One attempt per display round, not per peer. STOP also fences an SDR-only monitor. */
internal class Hdr10Rounds {
    private var latest = -1
    private var lastFailureMs: Long? = null
    private var failures = 0

    fun retryVideo(nowMs: Long): Boolean {
        if (lastFailureMs?.let { nowMs - it >= 30_000 } != false) failures = 0
        lastFailureMs = nowMs
        return ++failures <= 2
    }
    fun accept(message: Hdr10Offer): Boolean {
        if (message.round < latest || (message.round == latest && message.codecs != 0)) return false
        latest = message.round
        return true
    }
}
