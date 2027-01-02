package top.ozaoza.remoe.rtc

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.view.Surface
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.nio.ByteBuffer
import java.util.ArrayDeque
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/** One HDR10 stream. The caller owns the Surface and guards callbacks against a stale session. */
class Hdr10Decoder(
    private val surface: Surface,
    private val codecBit: Int,
    private val width: Int,
    private val height: Int,
    private val fps: Int,
    private val onRendered: () -> Unit,
    private val onFailure: (String) -> Unit,
) : Closeable {
    private data class Frame(val data: ByteArray, val timestampUs: Long, val keyFrame: Boolean)
    private class DecoderFailure(message: String) : IllegalStateException(message)

    private val lock = ReentrantLock()
    private val wake = lock.newCondition()
    private val queue = ArrayDeque<Frame>()
    private var queuedBytes = 0
    private var pendingFrames = 0
    private val startedAt = SystemClock.elapsedRealtime()
    private var lastOutputProgress = startedAt
    private var outputSubmitted = false
    private var rendered = false
    private var explicitlyClosed = false
    @Volatile private var stopped = false
    @Volatile var outputCount = 0L
        private set

    // Separate from MediaCodec calls: a wedged vendor driver must not block the fallback callback.
    private val events = HandlerThread("remoe-hdr10-events").apply { start() }
    private val handler = Handler(events.looper)
    private val worker = Thread(::decode, "remoe-hdr10-decode")
    private val watchdog = object : Runnable {
        override fun run() {
            lock.withLock {
                if (stopped) return
                val now = SystemClock.elapsedRealtime()
                when {
                    !rendered && now - startedAt >= FIRST_FRAME_TIMEOUT_MS ->
                        failLocked("HDR10 首帧显示超时")
                    rendered && pendingFrames != 0 && now - lastOutputProgress >= OUTPUT_TIMEOUT_MS ->
                        failLocked("HDR10 解码输出超时")
                    else -> handler.postDelayed(this, WATCHDOG_INTERVAL_MS)
                }
            }
        }
    }

    init {
        handler.postDelayed(watchdog, WATCHDOG_INTERVAL_MS)
        worker.start()
    }

    /** Does not wait for the codec; the caller must not mutate [data] after submitting it. */
    fun submit(data: ByteArray, timestampUs: Long, keyFrame: Boolean) = lock.withLock {
        if (stopped) return
        if (data.isEmpty() || data.size > MAX_FRAME_BYTES || timestampUs < 0) {
            failLocked("无效的 HDR10 视频帧")
            return
        }
        if (queue.size >= MAX_QUEUED_FRAMES || data.size > MAX_QUEUED_BYTES - queuedBytes) {
            // Dropping a predictive frame would corrupt the chain; exit to SDR instead.
            failLocked("HDR10 解码输入队列已满")
            return
        }
        queue.addLast(Frame(data, timestampUs, keyFrame))
        queuedBytes += data.size
        if (pendingFrames++ == 0) lastOutputProgress = SystemClock.elapsedRealtime()
        wake.signal()
    }

    override fun close() {
        lock.withLock {
            if (explicitlyClosed) return
            explicitlyClosed = true
            stopLocked()
        }
        handler.removeCallbacksAndMessages(null)
        events.quitSafely()
        // Only the worker owns MediaCodec; do not stop/release it concurrently or wait forever.
        if (Thread.currentThread() !== worker && Thread.currentThread() !== events) {
            try {
                worker.join(CLOSE_WAIT_MS)
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
            }
        }
    }

    private fun stopLocked() {
        stopped = true
        queue.clear()
        queuedBytes = 0
        wake.signalAll()
    }

    private fun failLocked(reason: String) {
        if (stopped) return
        stopLocked()
        handler.removeCallbacks(watchdog)
        handler.post {
            try {
                if (lock.withLock { !explicitlyClosed }) onFailure(reason)
            } catch (_: Exception) {
                // A client callback must not crash the event thread or prevent cleanup.
            } finally {
                events.quitSafely()
            }
        }
    }

    private fun takeFrame(): Frame? = lock.withLock {
        // If the codec still owes output, return promptly and continue draining.
        while (!stopped && queue.isEmpty() && pendingFrames == 0) wake.await()
        if (stopped) return null
        queue.pollFirst()?.also { queuedBytes -= it.data.size }
    }

    private fun frameRendered(timestampUs: Long) {
        val notify = lock.withLock {
            // Android may deliver an EOS render notification with Long.MAX_VALUE.
            if (stopped || rendered || !outputSubmitted || timestampUs < 0 || timestampUs == Long.MAX_VALUE) {
                false
            } else {
                rendered = true
                true
            }
        }
        if (notify) {
            try {
                onRendered()
            } catch (_: Exception) {
                lock.withLock { failLocked("HDR10 首帧通知失败") }
            }
        }
    }

    private fun openCodec(csd: ByteArray?): MediaCodec? {
        val candidates = Hdr10Support.decoders(codecBit, width, height, fps)
        val attempts = candidates.filter { it.lowLatency }.map { it to true } +
            candidates.map { it to false }
        for ((candidate, lowLatency) in attempts) {
            if (stopped) return null
            if (!surface.isValid) throw DecoderFailure("HDR10 显示 Surface 已失效")
            var codec: MediaCodec? = null
            try {
                val format = Hdr10Support.format(codecBit, width, height, fps).apply {
                    setInteger(MediaFormat.KEY_COLOR_STANDARD, MediaFormat.COLOR_STANDARD_BT2020)
                    setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_ST2084)
                    setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED)
                    setInteger(MediaFormat.KEY_PRIORITY, 0)
                    setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, MAX_FRAME_BYTES)
                    if (csd != null) setByteBuffer("csd-0", ByteBuffer.wrap(csd))
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && lowLatency) {
                        setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                    }
                }
                val trial = MediaCodec.createByCodecName(candidate.name)
                codec = trial
                if (stopped) {
                    release(trial)
                    return null
                }
                trial.configure(format, surface, null, 0)
                if (stopped) {
                    release(trial)
                    return null
                }
                trial.setOnFrameRenderedListener({ _, timestampUs, _ -> frameRendered(timestampUs) }, handler)
                trial.start()
                return trial
            } catch (_: Exception) {
                // A vendor can advertise a profile/low-latency mode but reject configure/start.
                release(codec)
            }
        }
        throw DecoderFailure("无法启动 HDR10 硬件解码器")
    }

    private fun decode() {
        var active: MediaCodec? = null
        try {
            val next = takeFrame() ?: return
            if (!next.keyFrame) throw DecoderFailure("HDR10 流未以关键帧开始")
            val csd = try {
                Hdr10StreamHeaders.validateFirstAccessUnit(codecBit, next.data)
            } catch (_: IllegalArgumentException) {
                throw DecoderFailure("HDR10 关键帧缺少有效的编码配置头")
            }
            val codec = openCodec(csd) ?: return
            active = codec
            drain(codec, next)
        } catch (error: Exception) {
            val reason = if (error is DecoderFailure) error.message ?: "HDR10 解码失败"
                else "HDR10 解码失败 (${error.javaClass.simpleName})"
            lock.withLock { failLocked(reason) }
        } finally {
            release(active)
        }
    }

    @Suppress("DEPRECATION") // INFO_OUTPUT_BUFFERS_CHANGED is harmless for Surface output.
    private fun drain(codec: MediaCodec, first: Frame) {
        val info = MediaCodec.BufferInfo()
        var next: Frame? = first
        var outputColorVerified = false
        while (!stopped) {
            val frame = next ?: takeFrame()
            if (stopped) return
            if (!surface.isValid) throw DecoderFailure("HDR10 显示 Surface 已失效")
            if (frame != null) {
                val index = codec.dequeueInputBuffer(CODEC_WAIT_US)
                if (stopped) return
                next = frame
                if (index >= 0) {
                    val input = codec.getInputBuffer(index)
                        ?: throw DecoderFailure("HDR10 解码器未提供输入缓冲区")
                    input.clear()
                    if (frame.data.size > input.remaining()) throw DecoderFailure("HDR10 视频帧超过解码缓冲区")
                    input.put(frame.data)
                    // Keep the first AU intact: the same key AU is also valid in-band configuration.
                    codec.queueInputBuffer(index, 0, frame.data.size, frame.timestampUs,
                        if (frame.keyFrame) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
                    next = null
                }
            }
            if (stopped) return
            val index = codec.dequeueOutputBuffer(info, if (frame == null) CODEC_WAIT_US else 0)
            if (stopped) return
            when {
                index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> outputColorVerified = false
                index == MediaCodec.INFO_TRY_AGAIN_LATER || index == MediaCodec.INFO_OUTPUT_BUFFERS_CHANGED -> Unit
                index < 0 -> throw DecoderFailure("HDR10 解码器返回无效的输出缓冲区")
                info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0 ->
                    throw DecoderFailure("HDR10 解码流意外结束")
                info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0 -> codec.releaseOutputBuffer(index, false)
                else -> {
                    if (!outputColorVerified) {
                        checkColor(codec.getOutputFormat(index))
                        outputColorVerified = true
                    }
                    lock.withLock {
                        if (stopped) return
                        outputSubmitted = true
                    }
                    codec.releaseOutputBuffer(index, true)
                    outputCount++
                    lock.withLock {
                        if (pendingFrames > 0) pendingFrames--
                        lastOutputProgress = SystemClock.elapsedRealtime()
                    }
                }
            }
        }
    }

    private fun checkColor(format: MediaFormat) {
        for ((key, expected) in HDR10_COLOR) {
            if (!format.containsKey(key)) {
                throw DecoderFailure("HDR10 解码器未报告完整的输出色彩信息")
            } else if (format.getInteger(key) != expected) {
                throw DecoderFailure("HDR10 解码输出不是 BT.2020 PQ 限幅")
            }
        }
    }

    private fun release(codec: MediaCodec?) {
        try {
            codec?.release()
        } catch (_: Exception) {
            // No other thread is allowed to touch this instance, including on timeout.
        }
    }

    private companion object {
        const val MAX_FRAME_BYTES = 8 * 1024 * 1024
        const val MAX_QUEUED_FRAMES = 6
        const val MAX_QUEUED_BYTES = 16 * 1024 * 1024
        const val FIRST_FRAME_TIMEOUT_MS = 5_000L
        const val OUTPUT_TIMEOUT_MS = 3_000L
        const val CLOSE_WAIT_MS = 100L
        const val WATCHDOG_INTERVAL_MS = 100L
        const val CODEC_WAIT_US = 5_000L
        val HDR10_COLOR = arrayOf(
            MediaFormat.KEY_COLOR_STANDARD to MediaFormat.COLOR_STANDARD_BT2020,
            MediaFormat.KEY_COLOR_TRANSFER to MediaFormat.COLOR_TRANSFER_ST2084,
            MediaFormat.KEY_COLOR_RANGE to MediaFormat.COLOR_RANGE_LIMITED,
        )
    }
}

/** Validate a complete initial NVENC access unit and return MediaCodec csd-0 if needed. */
internal object Hdr10StreamHeaders {
    private const val MAX_CSD_BYTES = 64 * 1024
    private val annexBStart = byteArrayOf(0, 0, 0, 1)

    fun validateFirstAccessUnit(codecBit: Int, frame: ByteArray): ByteArray? = when (codecBit) {
        Hdr10Support.AV1 -> {
            validateAv1(frame)
            // MediaCodec’s optional AV1 csd-0 is an av1C record, not a raw OBU. NVENC
            // supplies the sequence header in-band, so pass the complete key AU unmodified.
            null
        }
        Hdr10Support.HEVC -> hevc(frame)
        else -> throw IllegalArgumentException("invalid HDR10 codec bit")
    }

    private fun hevc(frame: ByteArray): ByteArray {
        var start = startCode(frame, 0)
        require(start >= 0)
        for (i in 0 until start) require(frame[i] == 0.toByte())
        val csd = ByteArrayOutputStream()
        var parameterSets = 0
        var foundIrap = false
        while (start >= 0) {
            val payload = start + if (frame[start + 2] == 1.toByte()) 3 else 4
            val next = startCode(frame, payload)
            val end = if (next < 0) frame.size else next
            require(end - payload > 2)
            val header = frame[payload].toInt() and 0xff
            require(header and 0x80 == 0 && frame[payload + 1].toInt() and 7 != 0)
            val type = (header ushr 1) and 0x3f
            when (type) {
                in 32..34 -> if (!foundIrap) {
                    var rbspEnd = end
                    while (rbspEnd > payload + 2 && frame[rbspEnd - 1] == 0.toByte()) rbspEnd--
                    val length = rbspEnd - payload
                    require(length > 2 && length <= MAX_CSD_BYTES - csd.size() - annexBStart.size)
                    csd.write(annexBStart)
                    csd.write(frame, payload, length)
                    parameterSets = parameterSets or (1 shl (type - 32))
                }
                in 0..31 -> if (!foundIrap) {
                    require(type in 16..21 && parameterSets == 0b111)
                    foundIrap = true
                }
            }
            start = next
        }
        require(foundIrap)
        return csd.toByteArray()
    }

    private fun startCode(bytes: ByteArray, from: Int): Int {
        for (i in from until bytes.size - 2) {
            if (bytes[i] == 0.toByte() && bytes[i + 1] == 0.toByte() &&
                (bytes[i + 2] == 1.toByte() || (i < bytes.size - 3 &&
                    bytes[i + 2] == 0.toByte() && bytes[i + 3] == 1.toByte()))
            ) return i
        }
        return -1
    }

    private fun validateAv1(frame: ByteArray) {
        var offset = 0
        var foundSequence = false
        var foundFrameHeader = false
        var foundFrame = false
        while (offset < frame.size) {
            val start = offset
            val header = frame[offset++].toInt() and 0xff
            require(header and 0x81 == 0 && header and 0x02 != 0) // reserved bits and low-overhead size field
            val type = (header ushr 3) and 0x0f
            if (header and 0x04 != 0) {
                require(offset < frame.size && frame[offset].toInt() and 0x07 == 0)
                offset++
            }
            var size = 0L
            var terminated = false
            for (i in 0 until 8) {
                require(offset < frame.size)
                val value = frame[offset++].toInt() and 0xff
                size = size or ((value and 0x7f).toLong() shl (7 * i))
                if (value and 0x80 == 0) {
                    terminated = true
                    break
                }
            }
            require(terminated && size <= frame.size - offset)
            val end = offset + size.toInt()
            when (type) {
                1 -> { // sequence header OBU, including its header and size field
                    require(!foundFrame && !foundSequence && size > 0 && end - start <= MAX_CSD_BYTES)
                    foundSequence = true
                }
                3 -> { // standalone frame header must be followed by tile data
                    require(foundSequence && size > 0)
                    foundFrameHeader = true
                }
                4 -> { // tile group
                    require(foundFrameHeader && size > 0)
                    foundFrame = true
                }
                6 -> { // frame header and tile data in one OBU
                    require(foundSequence && size > 0)
                    foundFrame = true
                    foundFrameHeader = false
                }
            }
            offset = end
        }
        require(foundFrame)
    }
}
