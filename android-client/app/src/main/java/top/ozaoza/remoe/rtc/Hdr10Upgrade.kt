package top.ozaoza.remoe.rtc

import android.os.SystemClock
import android.view.Display
import android.view.Surface
import java.io.Closeable
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import org.webrtc.DataChannel
import org.webrtc.PeerConnection

/** One upgrade attempt per negotiated display round. SDR/RTP is established first and never torn down here.
 * State lives on the session executor; WebRTC callbacks only copy bounded buffers and enqueue. */
internal class Hdr10Upgrade(
    private val executor: ScheduledExecutorService,
    private val allowedCodecs: Int,
    private val onActive: (Boolean) -> Unit,
    private val send: (ByteArray) -> Boolean,
    private val note: (String) -> Unit,
) : Closeable {
    private val rounds = Hdr10Rounds()
    private var offer: Hdr10Offer? = null
    private var peer: PeerConnection? = null
    private var fps = 0
    private var surface: Surface? = null
    private var display: Display? = null
    private var channel: DataChannel? = null
    private var chunks: Hdr10Chunks? = null
    private var decoder: Hdr10Decoder? = null
    private var watchdog: ScheduledFuture<*>? = null
    private var active = false
    @Volatile private var receivedBytes = 0L
    @Volatile private var metricsSource: Hdr10Decoder? = null
    private var codecLabel = ""
    private val metrics = RtcPerformanceStatsCalculator()

    fun resetStats() = metrics.reset()

    // Never sample the paused RTP track or mix counters across the transition.
    fun reportIfActive(report: (RtcPerformanceStats) -> Unit): Boolean {
        val source = metricsSource ?: return false
        val current = metrics.update(SystemClock.elapsedRealtimeNanos(), receivedBytes,
            source.outputCount, 0, codec = codecLabel)
        if (current != null && source === metricsSource) report(current.copy(hdr10 = true))
        return true
    }
    @Volatile private var done = false
    @Volatile var lastFrameAtMs = 0L
        private set
    private val queued = AtomicInteger()

    private fun post(action: () -> Unit) {
        if (done) return
        try {
            executor.execute {
                synchronized(this) {
                    if (!done) try { action() } catch (e: Exception) {
fallback("视频处理失败：${e.javaClass.simpleName}", recover = canRecoverVideo())
                    }
                }
            }
        } catch (_: java.util.concurrent.RejectedExecutionException) { /* session closed */ }
    }

    private fun canRecoverVideo() = surface?.isValid != true ||
        (active && rounds.retryVideo(SystemClock.elapsedRealtime()))

    fun setSurface(next: Surface?, screen: Display?) = post {
        if (chunks != null && (surface !== next || display?.displayId != screen?.displayId)) {
            fallback("等待显示表面恢复", recover = true)
        }
        surface = next
        display = screen
        prepare()
    }

    fun receive(message: ByteArray, connection: PeerConnection, frameRate: Int, tagged: Boolean) = post {
        val incoming = Hdr10Offer.decode(message, tagged)
        if (!rounds.accept(incoming)) return@post
        if (incoming.codecs == 0) {
            fallback("主机保持 SDR，轮次=${incoming.round}", notifyPeer = false)
            return@post
        }
        if (offer != null) endRound()
        require(frameRate in 1..240)
        offer = incoming
        peer = connection
        fps = frameRate
        prepare()
    }

    fun cancel() = post { if (offer != null) fallback("视频布局或尺寸变化") }

    private fun prepare() {
        val request = offer ?: return
        val target = surface ?: return
        if (!target.isValid) return // wait for surfaceChanged, not a peer failure
        val supported = Hdr10Support.codecMask(display, request.width, request.height, fps)
        val previous = chunks
        if (previous != null) {
            if (supported and previous.codecBit == 0) fallback("显示模式变化", recover = true)
            return
        }
        val bit = request.select(supported and allowedCodecs)
        // A display mode may temporarily report no HDR during rotation or screen-off.
        // Keep the pending offer until the DisplayListener reports the new mode.
        if (request.round != 0 && !Hdr10Support.hasHdrDisplay(display)) return
        if (bit == 0) return fallback("屏幕或硬件解码不支持此次规格")
        chunks = Hdr10Chunks(bit, request.round)
        val vc = channel ?: openChannel() ?: return fallback("可选视频通道不可用")
        val started = SystemClock.elapsedRealtime()
        watchdog = executor.scheduleWithFixedDelay({
            post {
                if (offer !== request) return@post
                if (!active && SystemClock.elapsedRealtime() - started > 5000) fallback("等待 HDR 首帧超时")
                else chunks?.checkTimeout()
            }
        }, 250, 250, TimeUnit.MILLISECONDS)
        checkChannel(vc)
    }

    private fun openChannel(): DataChannel? {
        val vc = peer?.createDataChannel("remoe-video", DataChannel.Init().apply {
            ordered = false
            maxRetransmits = 0
        }) ?: return null
        channel = vc
        vc.registerObserver(object : DataChannel.Observer {
            override fun onStateChange() = post { checkChannel(vc) }
            override fun onBufferedAmountChange(previousAmount: Long) = Unit
            override fun onMessage(buffer: DataChannel.Buffer) {
                if (done) return
                val src = buffer.data.duplicate()
                val count = queued.incrementAndGet()
                if (!buffer.binary || src.remaining() !in 37..16420 || count > 544) {
                    queued.decrementAndGet()
                    if (count <= 545) post { if (chunks != null) fallback("视频分块或队列超限") }
                    return
                }
                val bytes = ByteArray(src.remaining())
                src.get(bytes)
                post {
                    queued.decrementAndGet()
                    val assembly = chunks ?: return@post
                    var ready = assembly.push(bytes)
                    while (ready != null) {
                        receivedBytes += ready.data.size
                        lastFrameAtMs = SystemClock.elapsedRealtime()
                        checkNotNull(decoder).submit(ready.data, ready.timestampUs, ready.keyFrame)
                        ready = assembly.poll()
                    }
                }
            }
        })
        return vc
    }

    private fun checkChannel(vc: DataChannel) {
        if (channel !== vc || chunks == null) return
        when (vc.state()) {
            DataChannel.State.CONNECTING -> return
            DataChannel.State.OPEN -> if (decoder != null) return
            else -> return fallback("可选通道关闭")
        }
        val request = checkNotNull(offer)
        val bit = checkNotNull(chunks).codecBit
        decoder = Hdr10Decoder(checkNotNull(surface), bit, request.width, request.height, fps,
            onRendered = { post {
                if (offer === request && !active) {
                    active = true
                    codecLabel = if (bit == Hdr10Support.AV1) "AV1 HDR10" else "HEVC HDR10"
                    metricsSource = decoder
                    onActive(true)
                    note("HDR10 首帧已显示，编码位=$bit ${request.width}×${request.height}@$fps")
                }
            } },
            onFailure = { reason -> post {
                if (offer === request) fallback(reason, recover = canRecoverVideo())
            } },
        )
        if (!send(request.reply(bit))) fallback("升级确认发送失败")
    }

    private fun fallback(reason: String, notifyPeer: Boolean = true, recover: Boolean = false) {
        if (done) return
        if (notifyPeer) offer?.let { request ->
            runCatching { send(if (recover) request.pauseForRecovery() else request.reply(0)) }
        }
        note("使用 SDR：$reason")
        endRound()
    }

    // The peer, Surface and unordered channel outlive a monitor switch. Each new
    // offer owns fresh decoder state; old watchdog/render callbacks check identity.
    private fun endRound() {
        offer = null
        metricsSource = null
        watchdog?.cancel(false)
        watchdog = null
        if (active) onActive(false)
        active = false
        chunks = null
        runCatching { decoder?.close() }
        decoder = null
        lastFrameAtMs = 0L
        receivedBytes = 0L
        resetStats()
    }

    @Synchronized override fun close() {
        if (done) return
        done = true
        endRound()
        runCatching { channel?.unregisterObserver() }
        runCatching { channel?.close() }
        runCatching { channel?.dispose() }
        channel = null
        surface = null
        display = null
        peer = null
    }
}
