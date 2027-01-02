package top.ozaoza.remoe.rtc

import android.os.SystemClock
import android.view.Choreographer
import okhttp3.OkHttpClient
import org.webrtc.AudioTrack
import org.webrtc.DataChannel
import org.webrtc.CandidatePairChangeEvent
import org.webrtc.IceCandidate
import org.webrtc.IceCandidateErrorEvent
import org.webrtc.MediaConstraints
import org.webrtc.MediaStream
import org.webrtc.MediaStreamTrack
import org.webrtc.PeerConnection
import org.webrtc.RTCStats
import org.webrtc.RTCStatsReport
import org.webrtc.RtpReceiver
import org.webrtc.RtpTransceiver
import org.webrtc.SdpObserver
import org.webrtc.SessionDescription
import org.webrtc.VideoTrack
import top.ozaoza.remoe.clipboard.SessionClipboard
import top.ozaoza.remoe.clipboard.clipboardUtf8Size
import top.ozaoza.remoe.diagnostics.DiagnosticLog
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.ClockSyncCodec
import top.ozaoza.remoe.protocol.ClipboardCodec
import top.ozaoza.remoe.protocol.ClipboardHistory
import top.ozaoza.remoe.protocol.ClipboardHistoryCodec
import top.ozaoza.remoe.protocol.ClipboardText
import top.ozaoza.remoe.protocol.ProtocolException
import top.ozaoza.remoe.protocol.InputEventCodec
import top.ozaoza.remoe.protocol.TextInputCodec
import top.ozaoza.remoe.protocol.RemoteUnlockStateCodec
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.protocol.SignalFrame
import top.ozaoza.remoe.protocol.DisplayModes
import top.ozaoza.remoe.protocol.CodecSupport
import top.ozaoza.remoe.protocol.CodecSupportCodec
import top.ozaoza.remoe.protocol.VideoCodec
import top.ozaoza.remoe.protocol.DisplayModesCodec
import top.ozaoza.remoe.protocol.DisplayTargets
import top.ozaoza.remoe.protocol.DisplayTargetsCodec
import top.ozaoza.remoe.protocol.CursorStateCodec
import top.ozaoza.remoe.protocol.SelectDisplayCodec
import top.ozaoza.remoe.protocol.SignalFrameBuffer
import top.ozaoza.remoe.protocol.SignalFrameCodec
import top.ozaoza.remoe.protocol.SignalType
import top.ozaoza.remoe.protocol.StreamHeader
import top.ozaoza.remoe.protocol.StreamHeaderCodec
import top.ozaoza.remoe.protocol.StreamStatusCodec
import top.ozaoza.remoe.protocol.StreamReadyCodec
import top.ozaoza.remoe.signaling.ConnectionInvite
import top.ozaoza.remoe.signaling.SignalWebSocket
import java.nio.ByteBuffer
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit

class RtcSession(
    private val runtime: RtcRuntime,
    httpClient: OkHttpClient,
    private val invite: ConnectionInvite,
    private val clientConfig: ClientConfig,
    private val diagnostics: DiagnosticLog,
    private val observer: Observer,
    /**
     * Which codecs this client can decode, as a [Protocol.CODEC_BIT_AV1]-style mask.
     *
     * Sent to the Host right after [ClientConfig] (see [maybeStartStream]) because the Host resolves
     * the codec before building its encoder. Defaulting to "everything" keeps every existing caller
     * working: the Host still decides what is actually used, and can only ever pick something this
     * client really supports once the picker narrows the mask.
     */
    private val codecMask: Int = Protocol.ALL_CODEC_BITS,
    // Audio is an explicit receive-only opt-in, negotiated separately from video.
    private val receiveAudio: Boolean = false,
    private val audioBitrateKbps: Int = OpusSdp.DEFAULT_BITRATE_KBPS,
    private val weakNetwork: Boolean = false,
    private val dynamicResolution: Boolean = false,
    initiallyMuted: Boolean = false,
    private val foregroundWifi: () -> Boolean = { false },
    private val preferHdr10: Boolean = false,
) {
    init {
        if (receiveAudio) OpusSdp.bitrateBps(audioBitrateKbps)
    }

    interface Observer {
        fun onStatus(message: String)
        fun onVideoTrack(track: VideoTrack)
        fun onHdr10Active(active: Boolean) = Unit
        fun onStreamHeader(header: StreamHeader, desktopIndependent: Boolean)
        /** Which resolutions the Host will accept; see [DisplayModes]. */
        fun onDisplayModes(modes: DisplayModes)

        /**
         * Where the Host's **system** cursor is (sent only to a client that advertised
         * `CLIENT_FLAG_CURSOR_STATE`).
         *
         * ★ Coordinates are normalised to the captured output (0..65535) - the same form the
         * overlay pointer already consumes.
         */
        fun onCursorState(state: top.ozaoza.remoe.protocol.CursorState)
        /** Which screens the Host can capture; see [DisplayTargets]. */
        fun onDisplayTargets(targets: DisplayTargets)
        /** Which codecs the Host can encode, and which it chose; see [CodecSupport]. */
        fun onCodecSupport(support: CodecSupport)
        /** The Host's clipboard history, newest first; see [ClipboardHistory]. */
        fun onClipboardHistory(history: ClipboardHistory)
        /** This session's CLIP text or availability changed; independent of the Host's history. */
        fun onClipboardChanged() = Unit
        fun onPerformanceStats(stats: RtcPerformanceStats)
        fun onDiagnostics(summary: String)
        fun onError(message: String)
        fun onLinkCheck(reporter: RtcSession)
        fun onConnectionReplaced(reporter: RtcSession)
    }

    internal val clipboard: SessionClipboard = SessionClipboard()
    private val clipboardTextEnabled = clientConfig.flags and Protocol.CLIENT_FLAG_CLIPBOARD_TEXT != 0
    private val signalBuffer = SignalFrameBuffer()
    private val pendingCandidates = mutableListOf<IceCandidate>()
    private val remoteMidToMLineIndex = mutableMapOf<String, Int>()
    private val statsExecutor = Executors.newSingleThreadScheduledExecutor()
    private val hdr10 = if (preferHdr10) Hdr10Upgrade(
        statsExecutor, codecMask, { active ->
            performanceStatsCalculator.reset()
            observer.onHdr10Active(active)
        }, ::sendControl, { diagnostics.append("hdr", it) },
    ) else null
    val lastHdr10FrameAtMs: Long get() = hdr10?.lastFrameAtMs ?: 0L
    fun setHdr10Surface(surface: android.view.Surface?, display: android.view.Display?) {
        hdr10?.setSurface(surface, display)
    }
    private val handover = IceHandover()
    private val link = LinkLiveness()
    private var handoverTimeout: ScheduledFuture<*>? = null
    private val signalSocket = SignalWebSocket(
        httpClient,
        invite.websocketUrl,
        SignalListener(),
    )
    private var statsTask: ScheduledFuture<*>? = null
    private var peer: PeerConnection? = null
    private var control: DataChannel? = null
    private var remoteTrack: VideoTrack? = null
    @Volatile
    private var opusOffered = false
    @Volatile
    private var opusPlayoutBitrate: Int? = null
    private val playback = RemotePlayback(initiallyMuted)
    val audioAvailable: Boolean get() = playback.available
    val audioPlaying: Boolean get() = playback.enabled

    @Synchronized
    fun setPlaybackEnabled(enabled: Boolean): Boolean {
        val connection = peer ?: return false
        if (stopped || wasReplaced) return false
        return playback.change(enabled) { connection.setAudioPlayout(it) }
    }
    private var remoteDescriptionStarted = false
    private var remoteDescriptionSet = false
    private var pairedAnswer: PairedWire.Answer? = null
    // Set once the first RMCF was accepted by the reliable control channel.
    private var pairedWire: PairedWire? = null
    private val bootstrap = IceBootstrap()
    private var textSequence = 0u
    private var clipboardSequence = 0u
    private var videoTrackReady = false
    @Volatile
    private var remoteAcknowledged = false
    @Volatile
    private var bootstrapComplete = false
    private var streamRequested = false
    private var streamHeader: StreamHeader? = null
    private var localCandidateCount = 0
    private var remoteCandidateCount = 0
    private var lastIceStatsSummary: String? = null

    /** 上次记下的"一个视频包都没进来"的说明，避免每秒刷一行；见 [reportNoInboundRtp]。 */
    private var lastNoInboundNote: String? = null
    private val performanceStatsCalculator = RtcPerformanceStatsCalculator()
    private val receivedSignalCounts = mutableMapOf<SignalType, Int>()
    private var remoteSdpObserver: SdpObserver? = null
    private var inputSequence = 0u
    private val inputChoreographer = Choreographer.getInstance()
    private val inputFrameCallback = Choreographer.FrameCallback { onInputFrame() }
    private val moves = PointerMoves(
        congested = { (control?.bufferedAmount() ?: 0L) > MAX_BUFFERED_INPUT_BYTES },
        postFrame = { inputChoreographer.postFrameCallback(inputFrameCallback) },
        send = ::sendInputNow,
    )
    @Volatile
    private var stopped = false
    internal val replacementKey = Any()
    @Volatile
    var wasReplaced: Boolean = false
        private set
    @Volatile
    private var performanceStatsEnabled = false

    /**
     * The Host understands the encode-time field — it sent the 24-byte form of `StreamStatus`.
     *
     * ★ Load-bearing: [InputType.SET_TELEMETRY] is only ever sent once this is true. An older Host
     * ends the session over an input type it does not recognise, so guessing here would turn "show me
     * the encode time" into "drop the connection".
     */
    private var hostSupportsEncodeTime = false

    /**
     * Whether this Host understands [InputType.REQUEST_VIRTUAL_DISPLAY] (0.8.9 or newer).
     *
     * ★★ Load-bearing: an older Host **ends the session** over an unrecognised input type, so this
     * is the difference between "the feature is missing" and "the connection just dropped". Set from
     * the DisplayModes report's `virtualRequestable` flag and never cleared - a session's Host does
     * not change generation underneath it.
     */
    private var hostSupportsVirtualRequest = false

    /**
     * Whether this Host understands [InputType.SET_CURSOR_COMPOSITING] (0.8.12 or newer).
     *
     * ★★ Load-bearing, same as [hostSupportsVirtualRequest]: an older Host **ends the session** over
     * an unrecognised input type. Not sending the request at all is a perfectly good outcome - it
     * leaves the Host on its historical behaviour.
     */
    private var hostSupportsCursorCompositing = false

    /**
     * Whether this Host understands [InputType.REQUEST_CLIPBOARD_HISTORY] (0.8.15 or newer).
     *
     * ★★ Load-bearing, same as the two flags above: an older Host **ends the session** over an
     * unrecognised input type. Set from the DisplayModes report's `clipboardHistory` flag and never
     * cleared.
     */
    private var hostSupportsClipboardHistory = false

    /** True while the clipboard-history panel is open and the Host should keep the list flowing. */
    private var wantsClipboardHistory = false

    /** The subscription actually put on the wire, so it is not re-sent on every DisplayModes tick. */
    private var subscribedClipboardHistory = false

    /** What the UI wants, whether or not the Host can deliver it yet (the order can arrive first). */
    private var wantsEncodeStats = false

    /** The subscription the Host has actually acknowledged, so repeats are not sent every second. */
    private var subscribedTelemetryFlags = 0

    /** Latest per-frame encode time from the Host, in microseconds; null = never told. */
    @Volatile
    private var hostEncodeTimeUs: Int? = null

    fun connect() {
        check(!stopped) { "session is stopped" }
        status("正在注册邀请…")
        diagnostics.append("signal", "Connecting to WSS host=${invite.displayHost}")
        signalSocket.connect()
    }

    /**
     * Whether this session has already been torn down.
     *
     * ★ MainActivity needs to ask. When the app comes back to the foreground after a long spell in
     * the background it holds a session object, and "the object exists" is not the same question as
     * "the connection is still alive" — reconnecting on a live session would drop a working stream,
     * and resuming a dead one is the whole point of the background/foreground handling.
     */
    val isClosed: Boolean
        @Synchronized get() = stopped

    val isMigratingNetwork: Boolean
        get() = synchronized(handover) { !stopped && handover.pending(SystemClock.elapsedRealtime()) }

    @Synchronized
    fun sendInput(event: RemoteInputEvent): Boolean {
        if (event.type == InputType.REQUEST_REMOTE_UNLOCK) return false
        if (stopped || !bootstrapComplete || streamHeader == null) return false
        if (event.type == InputType.MOUSE_MOVE) return moves.offer(event)
        // Preserve ordering for button and wheel input, especially drag release.
        if (!moves.flush()) return false
        return sendInputNow(event)
    }

    /** Emits [backspaces] deletes and then inserts [text] into the Host's focused control. */
    @Synchronized
    fun sendTextInput(backspaces: Int, text: String): Boolean {
        if ((backspaces <= 0 && text.isEmpty()) || stopped) return backspaces <= 0 && text.isEmpty()
        if (!bootstrapComplete || streamHeader == null) return false
        if (!moves.flush()) return false
        return sendControl(TextInputCodec.encode(backspaces, text, textSequence++))
    }

    /** Sends one explicitly supplied clipboard text. Success is local channel acceptance, not a Host ACK. */
    @Synchronized
    internal fun sendClipboardText(text: String): Boolean {
        if (stopped || !clipboardTextEnabled || !clipboard.isAvailable() || clipboardUtf8Size(text) == null) {
            return false
        }
        val sent = try {
            // The common control boundary translates the v11 packet once if this is a v12 session.
            sendControl(ClipboardCodec.encode(ClipboardText(text, clipboardSequence)))
        } catch (_: RuntimeException) {
            false
        }
        if (sent) clipboardSequence++
        return sent
    }

    /**
     * Asks the Host to capture a different screen.
     *
     * [instanceId] must come verbatim from a [top.ozaoza.remoe.protocol.DisplayTarget] the Host
     * reported - see the note on that type for why an index would be the wrong thing to send.
     */
    @Synchronized
    fun sendSelectDisplay(instanceId: String): Boolean {
        if (stopped || !bootstrapComplete || streamHeader == null) return false
        if (!moves.flush()) return false
        return sendControl(SelectDisplayCodec.encode(instanceId))
    }

    /**
     * Asks the Host to **keep its virtual display up** for the rest of this session; `keep = false`
     * withdraws that request.
     *
     * ★ Why this exists: while a physical monitor is attached the Host's policy deliberately takes
     * the virtual display down, so the only screen on offer is the physical one. This is how the
     * phone says "I am away from the machine, give me the virtual screen".
     *
     * ★ The Host makes the request stick by suppressing its own disable branch, and forgets it when
     * the session ends - so there is nothing to undo here on disconnect. Sending `false` is for a UI
     * that lets the user change their mind mid-session, not for teardown.
     *
     * ★★ Refuses on its own when the Host's generation is unknown. An older Host ends the session
     * over an unrecognised input type, so the guard has to live in the function that would do the
     * damage, not only at the call site.
     */
    @Synchronized
    fun sendRequestVirtualDisplay(keep: Boolean = true): Boolean {
        if (!hostSupportsVirtualRequest) return false
        return sendInput(
            RemoteInputEvent(
                type = InputType.REQUEST_VIRTUAL_DISPLAY,
                value1 = if (keep) 1 else 0,
            ),
        )
    }

    /**
     * Tells the Host whether the **system cursor** should be part of the video frame.
     *
     * `wantsSystemCursor = true` asks for it, `false` asks for a picture without it.
     *
     * ★★ The two ends must not both draw a pointer: this client normally draws its own (it walks
     * the pointer from the touches), and a system cursor in the frame as well shows up as a second
     * one. But when the user turns the virtual pointer off, the frame has to carry the real one -
     * DXGI's desktop texture does not contain it.
     *
     * ★★ Refuses on its own when the Host's generation is unknown, because an older Host ends the
     * session over an unrecognised input type. Not sending it is fine: the Host keeps whatever it
     * has always done.
     */
    @Synchronized
    fun sendSetCursorCompositing(wantsSystemCursor: Boolean): Boolean {
        if (!hostSupportsCursorCompositing) return false
        return sendInput(
            RemoteInputEvent(
                type = InputType.SET_CURSOR_COMPOSITING,
                value1 = if (wantsSystemCursor) 1 else 0,
            ),
        )
    }

    /**
     * Subscribes to (or unsubscribes from) the Host's clipboard history.
     *
     * ★ Call this when the panel opens/closes, not at connect time: while nobody is looking the Host
     * should not spend a WebRTC message on every copy. It keeps recording regardless, which is the
     * point of the feature - the list is there when you open the panel, including anything copied
     * before this session started.
     *
     * ★★ Refuses on its own when the Host's generation is unknown. An older Host ends the session
     * over an unrecognised input type, so the guard lives here rather than only at the call site.
     * The order is remembered either way and pushed as soon as DisplayModes proves support.
     */
    @Synchronized
    fun setClipboardHistoryEnabled(enabled: Boolean) {
        wantsClipboardHistory = enabled
        pushClipboardHistorySubscription()
    }

    /**
     * Sends the pending subscription once the Host is known to understand it.
     *
     * Like [pushTelemetrySubscription], the wire state is recorded only after a successful send; a
     * request attempted before the stream is ready must be retried, not assumed delivered.
     */
    @Synchronized
    private fun pushClipboardHistorySubscription() {
        if (stopped || !hostSupportsClipboardHistory) return
        if (wantsClipboardHistory == subscribedClipboardHistory) return
        val sent = sendInputNow(
            RemoteInputEvent(
                type = InputType.REQUEST_CLIPBOARD_HISTORY,
                value1 = if (wantsClipboardHistory) 1 else 0,
            ),
        )
        if (sent) {
            subscribedClipboardHistory = wantsClipboardHistory
            diagnostics.append(
                "clipboard",
                "Host clipboard history subscription=${if (wantsClipboardHistory) "on" else "off"}",
            )
        }
    }

    @Synchronized
    fun setPerformanceStatsEnabled(enabled: Boolean) {
        if (stopped || performanceStatsEnabled == enabled) return
        performanceStatsEnabled = enabled
        hdr10?.resetStats()
        performanceStatsCalculator.reset()
        if (enabled) {
            startStats()
        } else {
            statsTask?.cancel(false)
            statsTask = null
        }
    }

    /**
     * Asks the Host to start (or stop) measuring its per-frame encode time.
     *
     * ★ This is what makes "do not compute it when nobody is looking" true. The capability bit in
     * ClientConfig says the client *can* parse the telemetry; this says whether the expensive part is
     * wanted **right now**. While the subscription is zero the Host neither times the encode nor
     * fills the field — and the field is the only reason that timer exists.
     *
     * Safe to call before the Host's generation is known: the request is remembered and sent as soon
     * as a 24-byte `StreamStatus` proves the Host understands it.
     */
    fun setEncodeStatsEnabled(enabled: Boolean) {
        wantsEncodeStats = enabled
        pushTelemetrySubscription()
    }

    /**
     * Sends the pending subscription, if the Host can take it and has not already been told.
     *
     * ★ Deliberately silent when the Host is old: there is nothing to fall back to, and the
     * diagnostic line written when the 20-byte form arrived already explains an empty readout.
     * Sending anyway would end the session (an unrecognised input type is fatal to the Host).
     */
    private fun pushTelemetrySubscription() {
        if (stopped || !hostSupportsEncodeTime) return
        val flags = if (wantsEncodeStats) Protocol.TELEMETRY_FLAG_ENCODE_TIME else 0
        if (flags == subscribedTelemetryFlags) return
        val sent = sendInputNow(
            RemoteInputEvent(type = InputType.SET_TELEMETRY, flags = 0, value1 = flags),
        )
        // Remember it only once it is actually on the wire: a send attempted before the stream was
        // ready would otherwise be recorded as delivered and never retried.
        if (sent) {
            subscribedTelemetryFlags = flags
            diagnostics.append("telemetry", "Host telemetry subscription flags=$flags")
        }
    }

    @Synchronized
    fun close(reason: String = "已断开") {
        if (stopped) return
        stopped = true
        clearHandover()
        closeSessionClipboard()
        moves.clear()
        inputChoreographer.removeFrameCallback(inputFrameCallback)
        statsTask?.cancel(false)
        statsTask = null
        hdr10?.close()
        statsExecutor.shutdownNow()
        runCatching { control?.unregisterObserver() }
        runCatching { control?.close() }
        runCatching { control?.dispose() }
        control = null
        runCatching { peer?.close() }
        runCatching { peer?.dispose() }
        peer = null
        signalSocket.close()
        diagnostics.append("lifecycle", "RtcSession disposed: $reason")
        observer.onStatus(reason)
    }

    private fun createPeerConnection() {
        if (stopped) return
        val iceServer = PeerConnection.IceServer.builder(invite.stunUrl).createIceServer()
        val configuration = PeerConnection.RTCConfiguration(listOf(iceServer)).apply {
            bundlePolicy = PeerConnection.BundlePolicy.MAXBUNDLE
            iceTransportsType = PeerConnection.IceTransportsType.ALL
            continualGatheringPolicy = PeerConnection.ContinualGatheringPolicy.GATHER_CONTINUALLY
            sdpSemantics = PeerConnection.SdpSemantics.UNIFIED_PLAN
            enableIceGatheringOnAnyAddressPorts = true
        }
        diagnostics.append("ice", "Continual ICE gathering enabled")
        val created = runtime.peerConnectionFactory.createPeerConnection(configuration, PeerObserver())
            ?: return fail("无法创建 PeerConnection")
        peer = created

        val transceiver = created.addTransceiver(
            MediaStreamTrack.MediaType.MEDIA_TYPE_VIDEO,
            RtpTransceiver.RtpTransceiverInit(RtpTransceiver.RtpTransceiverDirection.RECV_ONLY),
        )
        val receiverCodecs = runtime.peerConnectionFactory
            .getRtpReceiverCapabilities(MediaStreamTrack.MediaType.MEDIA_TYPE_VIDEO)
            .codecs
        // ★ Logged because *this* list — not the phone's MediaCodec list — decides which codecs can
        // appear in the offer. The picker asks MediaCodec ("is there a decoder chip?"); only this
        // answers "will libwebrtc actually use it?", and the two can disagree.
        val availableMimeTypes = receiverCodecs.map { it.mimeType }.distinct().sorted()
        diagnostics.append("codec", "Receiver capabilities: " + availableMimeTypes.joinToString("|"))

        // ★ The user's choice, expressed where it can still take effect: **in the offer**.
        //
        // The host resolves the codec while it builds the video track — the SDP line, the RTP
        // packetizer and the encoder are all fixed at that moment, which is before the in-band
        // `REPORT_VIDEO_CODECS` is read. Narrowing the preferences here is therefore what makes
        // "选择 H265 后重连" actually change the stream; the report stays as the host's confirmation
        // of intent, not as the thing that selects the codec.
        val preferredCodecs = receiverCodecs.filter { codec ->
            val bit = when (codec.mimeType.lowercase()) {
                "video/av1" -> Protocol.CODEC_BIT_AV1
                "video/h265" -> Protocol.CODEC_BIT_H265
                "video/h264" -> Protocol.CODEC_BIT_H264
                else -> return@filter false
            }
            codecMask and bit != 0
        }
        if (preferredCodecs.isEmpty()) {
            // ★ Say why, instead of continuing. With an empty list the call below is skipped, the
            // factory's default list goes out, and the host would send whichever codec libwebrtc
            // happened to pick — surfacing as a black screen or a silently different codec, never as
            // "the codec you chose is not available in this build".
            return fail(
                "本机 WebRTC 不支持所选编码（可选：" +
                    availableMimeTypes.joinToString(" ") + "）",
            )
        }
        val result = transceiver.setCodecPreferences(preferredCodecs)
        diagnostics.append(
            "codec",
            "Requested ${preferredCodecs.joinToString("|") { it.mimeType }}" +
                " success=${result.isSuccess}",
        )

        val channel = created.createDataChannel("remoe-control", DataChannel.Init().apply {
            ordered = true
            maxRetransmits = -1
            maxRetransmitTimeMs = -1
        }) ?: return fail("无法创建 remoe-control DataChannel")
        control = channel
        channel.registerObserver(ControlObserver())

        // Keep video first and keep the original codec and control setup intact.
        val offerAudio = receiveAudio && prepareOpusReceive(created)
        status("正在交换 SDP/ICE…")
        created.createOffer(CreateOfferObserver(offerAudio), MediaConstraints())
    }

    private fun prepareOpusReceive(created: PeerConnection): Boolean {
        var audio: RtpTransceiver? = null
        val configured = runCatching {
            val opus = runtime.peerConnectionFactory
                .getRtpReceiverCapabilities(MediaStreamTrack.MediaType.MEDIA_TYPE_AUDIO)
                .codecs.filter { it.mimeType.equals("audio/opus", ignoreCase = true) }
            if (opus.isEmpty()) return@runCatching false
            created.setAudioRecording(false)
            // Unmute only after the native peer accepts a compatible answer.
            created.setAudioPlayout(false)
            val transceiver = created.addTransceiver(
                MediaStreamTrack.MediaType.MEDIA_TYPE_AUDIO,
                RtpTransceiver.RtpTransceiverInit(RtpTransceiver.RtpTransceiverDirection.RECV_ONLY),
            ) ?: return@runCatching false
            audio = transceiver
            transceiver.setCodecPreferences(opus).isSuccess
        }.getOrDefault(false)
        if (!configured) {
            runCatching { audio?.stopStandard() }
            diagnostics.append("audio", "Opus receiver unavailable; continuing without playback")
        }
        return configured
    }

    private inner class CreateOfferObserver(private val offerAudio: Boolean) : SimpleSdpObserver() {
        override fun onCreateSuccess(description: SessionDescription) {
            val currentPeer = peer ?: return
            val opusSdp = if (offerAudio) OpusSdp.withReceiveBitrate(description.description, audioBitrateKbps) else null
            if (offerAudio && opusSdp == null) {
                diagnostics.append("audio", "No usable native Opus offer; continuing without playback")
            }
            val offer = opusSdp?.let { SessionDescription(description.type, it) } ?: description
            setOffer(currentPeer, offer, fallback = description.takeIf { opusSdp != null })
        }

        private fun setOffer(
            currentPeer: PeerConnection,
            description: SessionDescription,
            fallback: SessionDescription?,
        ) {
            currentPeer.setLocalDescription(object : SimpleSdpObserver() {
                override fun onSetSuccess() {
                    opusOffered = fallback != null
                    if (opusOffered) diagnostics.append("audio", "Requested Opus bitrate kbps=$audioBitrateKbps")
                    sendSignal(
                        SignalFrame(
                            SignalType.DESCRIPTION,
                            description.description,
                            description.type.canonicalForm(),
                        ),
                    )
                }

                override fun onSetFailure(error: String) {
                    if (fallback != null) {
                        if (stopped) return
                        diagnostics.append("audio", "Native SDP rejected Opus preference; retrying unmodified offer")
                        setOffer(currentPeer, fallback, fallback = null)
                    } else {
                        fail("设置 local SDP 失败：$error")
                    }
                }
            }, description)
        }

        override fun onCreateFailure(error: String) = fail("创建 SDP offer 失败：$error")
    }

    private fun handleIcePath(state: PeerConnection.IceConnectionState): Unit = synchronized(handover) {
        if (stopped || wasReplaced || !bootstrapComplete) return
        when (state) {
            PeerConnection.IceConnectionState.DISCONNECTED -> {
                val ticket = handover.begin(SystemClock.elapsedRealtime()) ?: return
                diagnostics.append("ice", "Direct path interrupted; trying alternate candidate pairs")
                handoverTimeout = statsExecutor.schedule({
                    // Never hold the callback lock while closing native WebRTC.
                    val expired = synchronized(handover) { handover.expire(ticket) }
                    if (expired) fail("网络切换后直连未恢复，正在重新连接")
                }, IceHandover.GRACE_MS, TimeUnit.MILLISECONDS)
            }
            PeerConnection.IceConnectionState.CONNECTED,
            PeerConnection.IceConnectionState.COMPLETED -> {
                if (handoverTimeout != null) diagnostics.append("ice", "Direct path recovered in session")
                clearHandover()
            }
            else -> Unit
        }
    }

    private fun clearHandover() = synchronized(handover) {
        handover.clear()
        handoverTimeout?.cancel(false)
        handoverTimeout = null
    }

    private inner class PeerObserver : PeerConnection.Observer {
        override fun onSignalingChange(state: PeerConnection.SignalingState) {
            diagnostics.append("peer", "signaling=$state")
        }

        override fun onIceConnectionChange(state: PeerConnection.IceConnectionState) {
            diagnostics.append("ice", "connection=$state")
            observer.onDiagnostics("ICE: $state")
            handleIcePath(state)
            if (state == PeerConnection.IceConnectionState.FAILED) {
                fail("ICE 直连失败；当前没有 TURN 回退")
            }
        }

        override fun onConnectionChange(state: PeerConnection.PeerConnectionState) {
            diagnostics.append("peer", "connection=$state")
            when (state) {
                PeerConnection.PeerConnectionState.CONNECTED -> updateClipboardTransport(true)
                PeerConnection.PeerConnectionState.DISCONNECTED,
                PeerConnection.PeerConnectionState.FAILED,
                PeerConnection.PeerConnectionState.CLOSED -> updateClipboardTransport(false)
                else -> Unit
            }
            if (state == PeerConnection.PeerConnectionState.FAILED) fail("PeerConnection 失败")
        }

        override fun onIceGatheringChange(state: PeerConnection.IceGatheringState) {
            diagnostics.append("ice", "gathering=$state")
        }

        override fun onIceCandidate(candidate: IceCandidate) {
            // After ACK the Host may leave its signaling loop. WebRTC can still run
            // connectivity checks on new interfaces against known Host candidates.
            if (stopped || bootstrap.acknowledgementSent) return
            localCandidateCount += 1
            diagnostics.append(
                "ice",
                "local candidate #$localCandidateCount mid=${candidate.sdpMid ?: "none"} " +
                    "mline=${candidate.sdpMLineIndex} ${candidateSummary(candidate.sdp)}",
            )
            sendSignal(
                SignalFrame(
                    SignalType.CANDIDATE,
                    candidate.sdp,
                    candidate.sdpMid ?: "0",
                ),
            )
        }

        override fun onIceCandidateError(event: IceCandidateErrorEvent) {
            diagnostics.append(
                "ice",
                "candidate error code=${event.errorCode} urlScheme=${event.url.substringBefore(':')} text=${event.errorText}",
            )
        }

        override fun onSelectedCandidatePairChanged(event: CandidatePairChangeEvent) {
            diagnostics.append(
                "ice",
                "selected local=${candidateSummary(event.local.sdp)} remote=${candidateSummary(event.remote.sdp)} reason=${event.reason}",
            )
        }

        override fun onTrack(transceiver: RtpTransceiver) {
            handleRemoteTrack(transceiver.receiver.track())
        }

        override fun onAddTrack(receiver: RtpReceiver, mediaStreams: Array<out MediaStream>) {
            handleRemoteTrack(receiver.track())
        }

        override fun onDataChannel(channel: DataChannel) {
            diagnostics.append("data", "Unexpected remote DataChannel label=${channel.label()}")
            channel.close()
            channel.dispose()
        }

        override fun onIceConnectionReceivingChange(receiving: Boolean) = Unit
        override fun onIceCandidatesRemoved(candidates: Array<out IceCandidate>) = Unit
        override fun onAddStream(stream: MediaStream) = Unit
        override fun onRemoveStream(stream: MediaStream) = Unit
        override fun onRenegotiationNeeded() = Unit
    }

    @Synchronized
    private fun handleRemoteTrack(track: MediaStreamTrack?) {
        if (stopped) return
        if (track is AudioTrack) {
            // No app-managed decoder or microphone track. Native WebRTC owns playout.
            runCatching { track.setEnabled(opusPlayoutBitrate != null) }
            return
        }
        if (track !is VideoTrack) return
        val existing = remoteTrack
        if (existing != null && existing.id() != track.id()) {
            fail("Host 发来了多个视频 Track")
            return
        }
        if (existing != null) return
        remoteTrack = track
        videoTrackReady = true
        diagnostics.append("video", "Remote VideoTrack attached id=${track.id()}")
        observer.onVideoTrack(track)
        maybeStartStream()
    }

    private inner class ControlObserver : DataChannel.Observer {
        override fun onStateChange() {
            val state = control?.state() ?: return
            diagnostics.append("data", "state=$state")
            when (state) {
                DataChannel.State.OPEN -> onReady(local = true)
                // A closing DataChannel cannot reopen, even if PeerConnection briefly recovers.
                DataChannel.State.CLOSING -> if (!stopped) closeSessionClipboard()
                DataChannel.State.CLOSED -> if (!stopped) fail("控制 DataChannel 已关闭")
                else -> Unit
            }
        }

        override fun onMessage(buffer: DataChannel.Buffer) {
            if (!buffer.binary) return fail("DataChannel 收到了非二进制消息")
            val source = buffer.data.duplicate()
            val bytes = ByteArray(source.remaining())
            source.get(bytes)
            handleControlMessage(bytes)
        }

        override fun onBufferedAmountChange(previousAmount: Long) = Unit
    }

    @Synchronized
    private fun handleControlMessage(bytes: ByteArray) {
        if (stopped || PairedWire.isUnsupportedFileFrame(bytes)) return
        try {
            val wire = pairedWire ?: throw ProtocolException("control message before ClientConfig")
            val magic = wire.normalizeInboundControl(bytes)
            if (magic == Protocol.CLOCK_SYNC_MAGIC) {
                if (link.reply(ClockSyncCodec.decodeResponse(bytes), SystemClock.elapsedRealtime())) {
                    diagnostics.append("network", "Paired CCLK heartbeat confirmed")
                }
                return
            }
            link.received(SystemClock.elapsedRealtime())
            if (magic == Hdr10Offer.MAGIC) {
                val connection = peer ?: return
                val header = streamHeader ?: return
                if (wire.requestsHdr10) hdr10?.receive(bytes, connection, header.fpsNum, wire.requestsHdrSwitch)
                return
            }
            if (magic == Protocol.CLIPBOARD_MAGIC) {
                if (!clipboardTextEnabled || !clipboard.isAvailable()) return
                val clip = ClipboardCodec.decode(bytes)
                diagnostics.append(
                    "clipboard",
                    "Received text bytes=${bytes.size - Protocol.CLIPBOARD_HEADER_SIZE} seq=${clip.sequence}",
                )
                if (clipboard.receive(clip.text)) observer.onClipboardChanged()
                return
            }
            // Decode and discard retired progress reports from older Hosts before the StreamHeader
            // fallback, which would otherwise reject the frame and end the session.
            if (magic == RemoteUnlockStateCodec.MAGIC) {
                RemoteUnlockStateCodec.decode(bytes)
                return
            }
            // ★★ 0.7.45: 剪贴板历史。同样必须在 StreamHeader 兜底之前 —— 不认识 magic 会走到
            //   那里并被判成非法控制消息。只有收到过 DisplayModes 的 clipboardHistory 位之后
            //   客户端才会订阅，所以旧主机不会发这条消息。
            if (magic == Protocol.CLIPBOARD_HISTORY_MAGIC) {
                val history = ClipboardHistoryCodec.decode(bytes)
                diagnostics.append(
                    "clipboard",
                    "Received history entries=${history.entries.size} seq=${history.sequence}",
                )
                observer.onClipboardHistory(history)
                return
            }
            // ★ Before the StreamHeader decode below, which is the fallback for
            // everything else and throws on an unknown magic. A DisplayModes
            // message that reached that call would be reported as an invalid
            // control message and drop the session.
            if (magic == Protocol.DISPLAY_MODES_MAGIC) {
                val modes = DisplayModesCodec.decode(bytes)
                // ★★ 0.7.31: 这一位就是"能不能发 REQUEST_VIRTUAL_DISPLAY"的全部依据。
                //   只置不放：同一个会话里主机不会退版本，而"收到过"比"最近一次是"更保守。
                if (modes.virtualRequestable) hostSupportsVirtualRequest = true
                if (modes.cursorCompositing) hostSupportsCursorCompositing = true
                if (modes.clipboardHistory) {
                    hostSupportsClipboardHistory = true
                    // ★ 0.7.45: 面板若已经打开（用户在等 DisplayModes 期间点了按钮），这里补发
                    //   订阅；否则那次点击会因为"能力未知"被跳过，之后也不会再发。
                    pushClipboardHistorySubscription()
                }
                diagnostics.append(
                    "display",
                    "Received display modes adjustable=${modes.adjustable} " +
                        "current=${modes.currentWidth}x${modes.currentHeight} " +
                        "count=${modes.sizes.size} " +
                        "virtualRequest=${modes.virtualRequestable} " +
                        "physicalPresent=${modes.physicalPresent}",
                )
                observer.onDisplayModes(modes)
                return
            }
            // ★ Also before the StreamHeader fallback, for the same reason.
            // ★★ 0.7.34: 系统光标的位置。
            //
            // ★★ 这个分支必须**先于** StreamHeader 兜底：不认识的 magic 会走到那里，被判成
            //    非法控制消息 ⇒ **踢会话**。而客户端一旦声明 CLIENT_FLAG_CURSOR_STATE，主机
            //    就会发它 —— 所以"先有解析、再声明能力位"是这个功能的正确顺序。
            if (magic == Protocol.CURSOR_STATE_MAGIC) {
                observer.onCursorState(CursorStateCodec.decode(bytes))
                return
            }
            if (magic == Protocol.DISPLAY_TARGETS_MAGIC) {                val targets = DisplayTargetsCodec.decode(bytes)
                diagnostics.append(
                    "display",
                    "Received display targets count=${targets.targets.size} " +
                        "current=${targets.targets.firstOrNull { it.current }?.instanceId ?: "-"}",
                )
                observer.onDisplayTargets(targets)
                return
            }
            // ★ Also before the StreamHeader fallback, for the same reason as the two above: that
            // branch treats anything it does not recognise as a StreamHeader, and a mismatch there
            // ends the session.
            if (magic == Protocol.CODEC_SUPPORT_MAGIC) {
                val support = CodecSupportCodec.decode(bytes)
                diagnostics.append(
                    "codec",
                    "Host support=" + support.entries.joinToString("|") {
                        it.codec.name + (if (it.hardware) "(hw)" else "") +
                            (if (it.supported) "" else "(unavailable)")
                    } + " chosen=" + support.current.name,
                )
                observer.onCodecSupport(support)
                return
            }
            // ★ Also before the StreamHeader fallback, and with a second reason of its own: this
            // message carries the Host's generation in `header_size`, which is what decides whether
            // InputType.SET_TELEMETRY may ever be sent at all.
            if (magic == Protocol.STREAM_STATUS_MAGIC) {
                val status = StreamStatusCodec.decode(bytes)
                hostEncodeTimeUs = status.encodeTimeUs
                if (status.encodeTimeUs != null) {
                    if (!hostSupportsEncodeTime) {
                        hostSupportsEncodeTime = true
                        diagnostics.append("telemetry", "Host supports encode-time telemetry")
                        // The user may have opened the performance panel before this arrived, in
                        // which case the subscription is owed now.
                        pushTelemetrySubscription()
                    }
                } else if (!hostSupportsEncodeTime) {
                    diagnostics.append(
                        "telemetry",
                        "Host is older than 0.8.7 — encode-time telemetry unavailable",
                    )
                }
                return
            }
            val header = StreamHeaderCodec.decode(bytes)
            val isUpdate = streamHeader != null
            if (isUpdate) hdr10?.cancel()
            streamHeader = header
            diagnostics.append(
                "stream",
                (if (isUpdate) "resize " else "") +
                    "codec=${header.codec} ${header.width}x${header.height}@${header.fpsNum} " +
                    "bitrate=${header.bitrateBps}",
            )
            // ★ The host announces the codec it settled on instead of letting this side assume its
            // request was honoured, so a disagreement is detectable — say it out loud.
            //
            // A mismatch means the picture cannot decode, and "the codec is not the one you picked"
            // is a far more useful answer than the black screen this used to produce with nothing
            // in the log to explain it (2026-09-28: H.265 requested, AV1 on the wire).
            if ((header.codec.codecBit and codecMask) == 0) {
                diagnostics.append(
                    "codec",
                    "Host chose ${header.codec.name}, which this client did not offer " +
                        "(${VideoCodec.describeMask(codecMask)}) — the stream will not decode",
                )
            }
            observer.onStreamHeader(header, wire.usesDesktopGeometry)
            // Only the first header completes the handshake. A later header means
            // the host switched displays and is re-announcing the captured size:
            // the client must adopt the new geometry, but a second StreamReady
            // would re-run the bootstrap on the host side.
            if (isUpdate) return
            if (!sendControl(StreamReadyCodec.encode())) throw IllegalStateException("发送 StreamReady 失败")
            if (wire.version == PairedWire.PAIRED_VERSION) {
                // Dedicated to the stream; shutdownNow() cancels it even with stats off.
                statsExecutor.scheduleWithFixedDelay(::probeLink, 0, 500, TimeUnit.MILLISECONDS)
            }
            if (clipboardTextEnabled) {
                clipboard.markStreamReady()
                observer.onClipboardChanged()
            }
            status("等待第一张 ${header.codec} 画面…")
        } catch (error: Throwable) {
            fail("控制消息无效：${error.message}")
        }
    }

    private fun updateClipboardTransport(connected: Boolean) {
        if (clipboardTextEnabled && clipboard.setTransportConnected(connected)) observer.onClipboardChanged()
    }

    private fun closeSessionClipboard() {
        clipboard.close()
        if (clipboardTextEnabled) observer.onClipboardChanged()
    }

    private inner class SignalListener : SignalWebSocket.Listener {
        override fun onRegistered() {
            diagnostics.append("signal", "Invite registered")
            createPeerConnection()
        }

        override fun onBinaryMessage(bytes: ByteArray) {
            try {
                val frames = signalBuffer.push(bytes)
                diagnostics.append("signal", "Binary message bytes=${bytes.size} frames=${frames.size}")
                frames.forEach(::handleSignalFrame)
            } catch (error: Throwable) {
                fail("信令帧无效：${error.message}")
            }
        }

        override fun onFailure(message: String, cause: Throwable?) {
            diagnostics.append("signal", "$message (${cause?.javaClass?.simpleName ?: "no cause"})")
            if (!bootstrapComplete && !stopped) {
                fail(message)
            } else {
                diagnostics.append("signal", "WSS failed after bootstrap; keeping WebRTC session")
            }
        }

        override fun onClosed(reason: String) {
            if (!bootstrapComplete && !stopped) fail("WebRTC 握手完成前 WSS 关闭：$reason")
            else diagnostics.append("signal", "WSS closed after bootstrap")
        }

        override fun onReplaced() {
            // Only the UI knows whether recovery from this transport is still pending.
            wasReplaced = true
            observer.onConnectionReplaced(this@RtcSession)
        }
    }

    private fun handleSignalFrame(frame: SignalFrame) {
        if (stopped) return
        val frameCount = synchronized(this) {
            val count = (receivedSignalCounts[frame.type] ?: 0) + 1
            receivedSignalCounts[frame.type] = count
            count
        }
        diagnostics.append("signal", "Received type=${frame.type} count=$frameCount")
        when (frame.type) {
            SignalType.DESCRIPTION -> {
                val firstDescription = synchronized(this) {
                    if (remoteDescriptionStarted) false else {
                        remoteDescriptionStarted = true
                        true
                    }
                }
                if (!firstDescription) return fail("Host 发来了多个 SDP description")
                val inlineCandidates = sdpCandidateSummaries(frame.value)
                diagnostics.append(
                    "signal",
                    "Remote SDP type=${frame.metadata} inlineICE=${inlineCandidates.size} " +
                        "endOfCandidates=${frame.value.lineSequence().any { it.trim() == "a=end-of-candidates" }}",
                )
                inlineCandidates.forEachIndexed { index, summary ->
                    diagnostics.append("ice", "remote SDP candidate #${index + 1} $summary")
                }
                synchronized(this) {
                    remoteMidToMLineIndex.clear()
                    remoteMidToMLineIndex.putAll(parseMidToMLineIndex(frame.value))
                }
                diagnostics.append("signal", "Remote SDP m-lines=${remoteMidToMLineIndex.size}")
                val description = SessionDescription(
                    SessionDescription.Type.fromCanonicalForm(frame.metadata),
                    frame.value,
                )
                val answer = PairedWire.parseAnswer(
                    if (description.type == SessionDescription.Type.ANSWER) frame.value else "",
                )
                opusPlayoutBitrate = if (opusOffered && description.type == SessionDescription.Type.ANSWER) {
                    OpusSdp.answerBitrateForPlayback(frame.value, audioBitrateKbps)
                } else null
                val callback = object : SimpleSdpObserver() {
                    override fun onSetSuccess() {
                        onRemoteDescriptionSet(answer)
                    }

                    override fun onSetFailure(error: String) {
                        remoteSdpObserver = null
                        fail("设置 remote SDP 失败：$error")
                    }
                }
                remoteSdpObserver = callback
                peer?.setRemoteDescription(callback, description)
            }
            SignalType.CANDIDATE -> {
                val mid = frame.metadata.ifBlank { "0" }
                val mLineIndex = synchronized(this) { remoteMidToMLineIndex[mid] ?: 0 }
                val candidate = IceCandidate(mid, mLineIndex, frame.value)
                val candidateCount = synchronized(this) {
                    remoteCandidateCount += 1
                    remoteCandidateCount
                }
                diagnostics.append(
                    "ice",
                    "remote candidate #$candidateCount mid=$mid mline=$mLineIndex " +
                        candidateSummary(frame.value),
                )
                val addNow = synchronized(this) {
                    if (remoteDescriptionSet) true
                    else {
                        pendingCandidates += candidate
                        false
                    }
                }
                if (addNow) addRemoteCandidate(candidate, "trickle")
            }
            SignalType.READY -> onReady(local = false)
            SignalType.ACKNOWLEDGED -> {
                remoteAcknowledged = true
                maybeFinishBootstrap()
            }
        }
    }

    @Synchronized
    private fun onRemoteDescriptionSet(answer: PairedWire.Answer) {
        if (stopped) return
        remoteSdpObserver = null
        pairedAnswer = answer
        remoteDescriptionSet = true
        val candidates = pendingCandidates.toList()
        pendingCandidates.clear()
        candidates.forEach { addRemoteCandidate(it, "queued trickle") }
        diagnostics.append("signal", "Remote SDP set; pending ICE=${candidates.size}")
        if (opusOffered && !stopped) {
            val bitrate = opusPlayoutBitrate
            if (bitrate == null) {
                diagnostics.append("audio", "No compatible Opus answer; continuing without playback")
            } else {
                // Playout was disabled before offering Opus, including on an automatic retry.
                val ok = playback.negotiated { checkNotNull(peer).setAudioPlayout(it) }
                diagnostics.append("audio", "Opus enabled=${playback.enabled} ok=$ok cap=$bitrate")
            }
        }
        maybeStartStream()
    }

    private fun addRemoteCandidate(candidate: IceCandidate, source: String) {
        val accepted = peer?.addIceCandidate(candidate) == true
        diagnostics.append("ice", "$source candidate accepted=$accepted")
        if (!accepted) fail("Host ICE candidate 无法加入 PeerConnection")
    }

    @Synchronized
    private fun onReady(local: Boolean) {
        if (stopped || bootstrap.acknowledgementSent) return
        if (local) {
            if (bootstrap.localReady) return
            sendSignal(SignalFrame(SignalType.READY))
            if (stopped) return
            bootstrap.localReady = true
        } else {
            bootstrap.remoteReady = true
        }
        if (!bootstrap.takeAck()) return
        sendSignal(SignalFrame(SignalType.ACKNOWLEDGED))
        maybeFinishBootstrap()
    }

    @Synchronized
    private fun maybeFinishBootstrap() {
        if (stopped || bootstrapComplete || !bootstrap.acknowledgementSent || !remoteAcknowledged) return
        bootstrapComplete = true
        status("WebRTC 已连接，正在请求视频…")
        diagnostics.append("signal", "Bootstrap complete")
        maybeStartStream()
    }

    @Synchronized
    private fun maybeStartStream() {
        if (stopped || streamRequested || !bootstrapComplete || !videoTrackReady) return
        val answer = pairedAnswer ?: return
        streamRequested = true
        val config = try {
            PairedWire.prepareConfig(
                clientConfig, answer,
                weakNetwork = weakNetwork, dynamicResolution = dynamicResolution,
                preferHdr10 = preferHdr10,
            )
        } catch (error: ProtocolException) {
            return fail("ClientConfig 无效：${error.message}")
        }
        if (!sendControlRaw(config.bytes)) {
            return fail("发送 ClientConfig 失败")
        }
        pairedWire = config.session
        if ((weakNetwork || dynamicResolution) && !answer.offersAdaptation) {
            diagnostics.append("data", "Host does not support requested network options; using classic mode")
        }
        diagnostics.append("data", "RMCF version=${config.session.version} flags=0x${config.session.flags.toString(16)}")
        // ★ Immediately after the Config, and before the Host builds its encoder — the only moment
        // at which the choice can still be applied (it ends up in the SDP and in every packet). The
        // Host waits for this only because the Config just advertised CLIENT_FLAG_CODEC_SELECTION.
        val offer = RemoteInputEvent(
            type = InputType.REPORT_VIDEO_CODECS,
            flags = 0,
            value1 = codecMask,
            value2 = 0,
        )
        if (!sendControl(InputEventCodec.encode(offer))) {
            fail("发送编解码能力上报失败")
        }
        diagnostics.append(
            "codec",
            "Reported decodable codecs=${VideoCodec.describeMask(codecMask)}",
        )
    }

    private fun sendSignal(frame: SignalFrame) {
        if (stopped) return
        val sent = signalSocket.send(SignalFrameCodec.encode(frame))
        diagnostics.append("signal", "Sent type=${frame.type} accepted=$sent")
        if (!sent && !(frame.type == SignalType.CANDIDATE && bootstrap.acknowledgementSent)) {
            fail("WSS 信令连接未打开")
        }
    }

    private fun sendControl(bytes: ByteArray): Boolean {
        val wire = pairedWire ?: return false
        return sendControlRaw(wire.encodeControl(bytes))
    }

    private fun sendControlRaw(bytes: ByteArray): Boolean {
        if (stopped) return false
        val channel = control ?: return false
        return channel.state() == DataChannel.State.OPEN &&
            channel.send(DataChannel.Buffer(ByteBuffer.wrap(bytes), true))
    }

    @Synchronized
    private fun onInputFrame() {
        if (!stopped) moves.onFrame()
    }

    private fun sendInputNow(event: RemoteInputEvent): Boolean {
        if (stopped || !bootstrapComplete || streamHeader == null) return false
        return sendControl(InputEventCodec.encode(event.copy(sequence = inputSequence++)))
    }

    // The timer only reports loss. MainActivity verifies the exact session again before
    // starting its normal close-off-main / fresh-invite flow. Never dispose from a callback.
    private fun probeLink() {
        val now = SystemClock.elapsedRealtime()
        synchronized(this) {
            if (stopped || wasReplaced) return
            if (!link.due(now, foregroundWifi())) return
            val probe = link.request(now)
            if ((control?.bufferedAmount() ?: Long.MAX_VALUE) <= MAX_BUFFERED_INPUT_BYTES &&
                sendControl(ClockSyncCodec.encodeRequest(probe))) {
                link.sent(probe)
            }
        }
        observer.onLinkCheck(this)
    }

    fun linkSilent(lastFrameMs: Long, switchedAt: Long? = null): Boolean = !stopped && !wasReplaced &&
        link.silent(SystemClock.elapsedRealtime(), lastFrameMs, switchedAt)

    fun linkQuiet(lastFrameMs: Long): Boolean = !stopped && !wasReplaced &&
        link.quiet(SystemClock.elapsedRealtime(), lastFrameMs)

    private fun startStats() {
        if (statsTask != null) return
        statsTask = statsExecutor.scheduleAtFixedRate(
            { if (!stopped) peer?.getStats(::reportStats) },
            0,
            1,
            TimeUnit.SECONDS,
        )
    }

    private fun reportStats(report: RTCStatsReport) {
        if (stopped || !performanceStatsEnabled) return
        reportIceStats(report)
        if (hdr10?.reportIfActive { stats ->
                observer.onPerformanceStats(stats.copy(encodeMs = hostEncodeTimeUs?.let { it / 1000.0 }))
            } == true) return
        val inbound = report.statsMap.values.firstOrNull { stat ->
            stat.type == "inbound-rtp" &&
                (stat.members["kind"] == "video" || stat.members["mediaType"] == "video")
        }
        // ★ 没有 `inbound-rtp` ⇒ **一个视频包都没进来过**（WebRTC 只在收到第一个 RTP 包之后
        //   才建立这条统计）。以前这里直接 `return`，日志里便一行都没有 —— 于是
        //   "Host 压根没发"和"统计没开"长得一模一样，而这两件事的处置完全不同。
        //   这是"连上却黑屏"最需要区分的一件事，所以现在把状态留下来。
        if (inbound == null) {
            reportNoInboundRtp(report)
            return
        }
        val members = inbound.members
        val codecId = members["codecId"] as? String
        val codec = codecId?.let { report.statsMap[it]?.members?.get("mimeType") as? String } ?: "unknown"
        // The panel shows this verbatim, so strip the mime prefix and turn the "not reported yet"
        // placeholder into an empty string — the UI renders that as a dash.
        val codecForPanel = codec.removePrefix("video/").takeIf { it != "unknown" } ?: ""
        val summary = buildString {
            append("codec=$codec")
            append(" decoder=${members["decoderImplementation"] ?: "unknown"}")
            append(" ${number(members["frameWidth"])}x${number(members["frameHeight"])}")
            append(" fps=${decimal(members["framesPerSecond"])}")
            append(" bytes=${number(members["bytesReceived"])}")
            append(" packets=${number(members["packetsReceived"])}")
            append(" lost=${number(members["packetsLost"])}")
            append(" jitter=${decimal(members["jitter"])}s")
            append(" decoded=${number(members["framesDecoded"])}")
            append(" decodeTime=${decimal(members["totalDecodeTime"])}s")
            append(" dropped=${number(members["framesDropped"])}")
        }
        diagnostics.append("stats", summary)
        performanceStatsCalculator.update(
            timestampNanos = SystemClock.elapsedRealtimeNanos(),
            bytesReceived = number(members["bytesReceived"]),
            framesDecoded = number(members["framesDecoded"] ?: members["framesReceived"]),
            packetsLost = number(members["packetsLost"]),
            // 累计秒数（Double）。解码器还没解出帧时 WebRTC 不提供这一项，缺省按 0 处理 ——
            // 于是"本次区间没有解码"会被算成 0 ms，正是想要的（没有帧就没有耗时）。
            totalDecodeTimeSeconds = (members["totalDecodeTime"] as? Number)?.toDouble() ?: 0.0,
            codec = codecForPanel,
        )?.let { stats ->
            // Host encode time rides on its own message, so it is merged in here — the panel is
            // redrawn from this callback, and it would otherwise never see the field update.
            observer.onPerformanceStats(
                stats.copy(encodeMs = hostEncodeTimeUs?.let { it / 1000.0 }),
            )
        }
    }

    private fun reportIceStats(report: RTCStatsReport) {
        val pairs = report.statsMap.values.filter { it.type == "candidate-pair" }
        if (pairs.isEmpty()) return
        val states = pairs.groupingBy { it.members["state"]?.toString() ?: "unknown" }
            .eachCount()
            .toSortedMap()
            .entries
            .joinToString(",") { "${it.key}:${it.value}" }
        val summary = buildString {
            append("pairs=${pairs.size} states=$states")
            append(" nominated=${pairs.count { it.members["nominated"] == true }}")
            // ★ 选中的是**哪一类**候选（host 内网 / srflx 公网映射 / relay 中转），以及本地一共
            //   收集到了哪几类 —— 这一条决定了"这条路有没有可能走通"：只有 host 时从移动网络
            //   进来必然打不通，完全没有 relay 时对称 NAT 下也没有兜底。此前日志里只有计数，
            //   于是"为什么连不上"只能靠猜。
            append(" selected=${selectedCandidatePairTypes(report.statsMap.values)}")
            append(" sent=${pairs.sumOf { number(it.members["requestsSent"]) }}")
            append(" recv=${pairs.sumOf { number(it.members["requestsReceived"]) }}")
            append(" responsesOut=${pairs.sumOf { number(it.members["responsesSent"]) }}")
            append(" responses=${pairs.sumOf { number(it.members["responsesReceived"]) }}")
            append(" bytesOut=${pairs.sumOf { number(it.members["bytesSent"]) }}")
            append(" bytesIn=${pairs.sumOf { number(it.members["bytesReceived"]) }}")
        }
        if (summary != lastIceStatsSummary) {
            lastIceStatsSummary = summary
            diagnostics.append("ice-stats", summary)
        }
    }

    /**
     * 选中那条路上的**候选类型**（`host` 内网 / `srflx` 公网映射 / `relay` TURN 中转），
     * 以及本地一共收集到了哪几类。
     *
     * ★ 理由见 [reportIceStats]：这是"这条路能不能走通"的直接证据，此前日志里只有计数。
     */
    private fun selectedCandidatePairTypes(all: Collection<RTCStats>): String {
        val nominated = all.firstOrNull {
            it.type == "candidate-pair" && it.members["nominated"] == true
        } ?: return "none"
        val byId = all.associateBy { it.id }
        fun typeOf(key: String): String {
            val id = nominated.members[key] as? String ?: return "?"
            return byId[id]?.members?.get("candidateType") as? String ?: "?"
        }
        val gathered = all.asSequence()
            .filter { it.type == "local-candidate" }
            .mapNotNull { it.members["candidateType"] as? String }
            .distinct()
            .sorted()
            .joinToString("+")
            .ifEmpty { "?" }
        return "${typeOf("localCandidateId")}/${typeOf("remoteCandidateId")} gathered=$gathered"
    }

    /**
     * 「一个视频包都没进来过」时也留一行日志 —— 见 [reportStats] 里调用它的理由。
     *
     * 带上 DTLS 与 ICE 的**实际状态**：它们能一句话区分"连接都没建好"与
     * "连接好了、就是没有视频流过来"，不必再翻别的行。
     */
    private fun reportNoInboundRtp(report: RTCStatsReport) {
        val all = report.statsMap.values
        val transport = all.firstOrNull { it.type == "transport" }
        val dtls = transport?.members?.get("dtlsState")?.toString() ?: "none"
        val ice = transport?.members?.get("iceState")?.toString()
            ?: all.firstOrNull { it.type == "candidate-pair" && it.members["nominated"] == true }
                ?.members?.get("state")?.toString()
            ?: "none"
        val note = "no inbound-rtp yet — no video packet has ever arrived " +
            "(dtls=$dtls ice=$ice selected=${selectedCandidatePairTypes(all)})"
        if (note == lastNoInboundNote) return
        lastNoInboundNote = note
        diagnostics.append("stats", note)
    }

    private fun number(value: Any?): Long = (value as? Number)?.toLong() ?: 0L
    private fun decimal(value: Any?): String = "%.3f".format((value as? Number)?.toDouble() ?: 0.0)

    private fun candidateSummary(sdp: String): String {
        val fields = sdp.trim().split(Regex("\\s+"))
        val protocol = fields.getOrNull(2)?.lowercase() ?: "unknown"
        val address = fields.getOrNull(4).orEmpty()
        val addressFamily = when {
            address.endsWith(".local", true) -> "mdns"
            ':' in address -> "ipv6"
            '.' in address -> "ipv4"
            else -> "unknown"
        }
        val typeIndex = fields.indexOf("typ")
        val type = if (typeIndex >= 0) fields.getOrNull(typeIndex + 1) ?: "unknown" else "unknown"
        return "type=$type protocol=$protocol family=$addressFamily"
    }

    private fun sdpCandidateSummaries(sdp: String): List<String> = sdp
        .lineSequence()
        .map(String::trim)
        .filter { it.startsWith("a=candidate:") }
        .map { candidateSummary(it.removePrefix("a=")) }
        .toList()

    private fun parseMidToMLineIndex(sdp: String): Map<String, Int> {
        val result = mutableMapOf<String, Int>()
        var mLineIndex = -1
        sdp.lineSequence().forEach { rawLine ->
            val line = rawLine.trim()
            if (line.startsWith("m=")) mLineIndex += 1
            else if (line.startsWith("a=mid:") && mLineIndex >= 0) {
                result[line.removePrefix("a=mid:")] = mLineIndex
            }
        }
        return result
    }

    private fun status(message: String) {
        diagnostics.append("status", message)
        observer.onStatus(message)
    }

    @Synchronized
    private fun fail(message: String) {
        if (stopped || wasReplaced) return
        diagnostics.append("error", message)
        close("连接已停止")
        observer.onError(message)
    }

    private open inner class SimpleSdpObserver : SdpObserver {
        override fun onCreateSuccess(description: SessionDescription) = Unit
        override fun onSetSuccess() = Unit
        override fun onCreateFailure(error: String) = fail(error)
        override fun onSetFailure(error: String) = fail(error)
    }

    private companion object {
        const val MAX_BUFFERED_INPUT_BYTES = 8L * 1024L
    }
}
