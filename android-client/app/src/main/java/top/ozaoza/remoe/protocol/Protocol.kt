package top.ozaoza.remoe.protocol

object Protocol {
    const val VERSION = 11

    const val CLIENT_CONFIG_MAGIC = 0x46434d52
    const val STREAM_MAGIC = 0x454f4d52
    const val STREAM_READY_MAGIC = 0x59445253
    const val CLOCK_SYNC_MAGIC = 0x4b4c4343
    const val INPUT_MAGIC = 0x54504e49
    const val CLIPBOARD_MAGIC = 0x50494c43
    const val SIGNAL_MAGIC = 0x534d5257

    /**
     * Host → Client: the Host's rolling text-clipboard history (newest first).
     *
     * ★ A different magic from [CLIPBOARD_MAGIC] on purpose. That one is the *current* clipboard and
     * is also sent client → host; this one carries a list and is host → client only. A separate
     * magic means a client that only knows the current-text message cannot mistake the list for text
     * — and a Host only sends it after [InputType.REQUEST_CLIPBOARD_HISTORY].
     */
    const val CLIPBOARD_HISTORY_MAGIC = 0x48504c43
    const val CLIPBOARD_HISTORY_HEADER_SIZE = 20

    /** Host-side history limits, mirrored by the decoder and the panel's wording. */
    const val MAX_CLIPBOARD_HISTORY_ENTRIES = 50
    const val MAX_CLIPBOARD_HISTORY_BYTES = 10 * 1024 * 1024


    /**
     * Host-to-client telemetry: the encoder's current bitrate targets, and — since Host 0.8.7 — how
     * long one frame takes to encode.
     *
     * ★ Sent only to a client that advertises [CLIENT_FLAG_STREAM_STATUS], and the encode-time field
     * inside it is only filled while the client is actually displaying it ([InputType.SET_TELEMETRY]).
     */
    const val STREAM_STATUS_MAGIC = 0x54534d52

    /**
     * `StreamStatus` as every Host before 0.8.7 sends it — no `encode_time_us`.
     *
     * ★ The size is how this client tells the two generations apart. A Host that sends 20 does not
     * understand [InputType.SET_TELEMETRY] and would **end the session** over an unrecognised input
     * type, so nothing may be subscribed until a 24 has been seen.
     */
    const val STREAM_STATUS_SIZE_LEGACY = 20

    /** `StreamStatus` with `encode_time_us` appended. */
    const val STREAM_STATUS_SIZE = 24
    const val CODEC_AV1 = 0x31305641
    const val CODEC_H265 = 0x35363248
    const val CODEC_H264 = 0x34363248

    const val CLIENT_CONFIG_SIZE = 36
    const val STREAM_HEADER_SIZE = 44
    const val STREAM_READY_SIZE = 8
    const val CLOCK_SYNC_REQUEST_SIZE = 24
    const val CLOCK_SYNC_RESPONSE_SIZE = 40
    const val INPUT_EVENT_SIZE = 24
    const val CLIPBOARD_HEADER_SIZE = 16
    const val TEXT_INPUT_MAGIC = 0x54585452
    const val TEXT_INPUT_HEADER_SIZE = 20
    const val MAX_TEXT_INPUT_SIZE = 64 * 1024

    /** Reserved client → host message magic for retired RDP unlock credentials. */
    const val UNLOCK_CREDENTIAL_MAGIC = 0x434c4e55

    /** Host → Client: unlock progress. `state` + `detail`, 20 bytes. See [RemoteUnlockStateCodec]. */
    const val REMOTE_UNLOCK_STATE_MAGIC = 0x53524c55
    const val SIGNAL_HEADER_SIZE = 20
    const val DISPLAY_MODES_MAGIC = 0x444f4d52
    const val DISPLAY_MODES_HEADER_SIZE = 24
    const val DISPLAY_MODE_FLAG_ADJUSTABLE = 1

    /**
     * The Host understands [InputType.REQUEST_VIRTUAL_DISPLAY].
     *
     * A **generation** flag, not a state: every Host from 0.8.9 on sets it. ★★ Load-bearing - an
     * older Host ends the session over an unrecognised input type, so the "open the virtual display"
     * entry must not even be offered until this bit has been seen.
     */
    const val DISPLAY_MODE_FLAG_VIRTUAL_REQUEST = 1 shl 1

    /**
     * At least one **physical** screen is usable right now.
     *
     * ★ Drives whether the "open the virtual display" entry is shown at all: with no physical screen
     * there is nothing to escape from, and an entry that does nothing reads as a broken feature.
     */
    const val DISPLAY_MODE_FLAG_PHYSICAL_PRESENT = 1 shl 2

    /**
     * The Host understands [InputType.SET_CURSOR_COMPOSITING].
     *
     * ★★ Load-bearing, same as [DISPLAY_MODE_FLAG_VIRTUAL_REQUEST]: an older Host ends the session
     * over an unrecognised input type, so the cursor-compositing request must not be sent until
     * this bit has been seen. A Host that never sets it keeps its historical behaviour.
     */
    const val DISPLAY_MODE_FLAG_CURSOR_COMPOSITING = 1 shl 3

    /**
     * The Host understands [InputType.REQUEST_CLIPBOARD_HISTORY] and can send
     * [CLIPBOARD_HISTORY_MAGIC] (Host 0.8.15+).
     *
     * ★★ Load-bearing, same as the two generation flags above: an older Host ends the session over
     * an unrecognised input type, so the client must not subscribe until this bit has been seen. It
     * also decides whether the clipboard-history entry is offered at all, because on an older Host
     * the panel could only ever show the current clipboard.
     */
    const val DISPLAY_MODE_FLAG_CLIPBOARD_HISTORY = 1 shl 4

    /** Legacy Host capability bit; decoded for wire compatibility, not acted on. */
    const val DISPLAY_MODE_FLAG_REMOTE_UNLOCK = 1 shl 6

    /** Host → Client: where the system cursor is. See [CursorState]. */
    const val CURSOR_STATE_MAGIC = 0x53525543
    const val CURSOR_STATE_SIZE = 24
    const val CURSOR_FLAG_VISIBLE = 1
    const val CURSOR_FLAG_EMBEDDED_IN_VIDEO = 1 shl 1
    const val CURSOR_FLAG_INSIDE_OUTPUT = 1 shl 2

    /** Client → Host: capture a different screen. Payload is the instance id. */
    const val SELECT_DISPLAY_MAGIC = 0x50534944
    const val SELECT_DISPLAY_HEADER_SIZE = 16

    /** Host → Client: which screens may be selected. */
    const val DISPLAY_TARGETS_MAGIC = 0x4e524353
    const val DISPLAY_TARGETS_HEADER_SIZE = 12
    const val DISPLAY_TARGET_ENTRY_SIZE = 20
    const val DISPLAY_TARGET_FLAG_CURRENT = 1
    const val MAX_DISPLAY_INSTANCE_ID_SIZE = 256

    /** Host → Client: which codecs the host can encode, and which one it chose for this session. */
    const val CODEC_SUPPORT_MAGIC = 0x50534443
    const val CODEC_SUPPORT_HEADER_SIZE = 16
    const val CODEC_SUPPORT_ENTRY_SIZE = 8
    const val CODEC_SUPPORT_FLAG_SUPPORTED = 1
    const val CODEC_SUPPORT_FLAG_HARDWARE = 2
    const val MAX_CODEC_SUPPORT_ENTRIES = 8

    /**
     * One bit per codec, as used by [InputType.REPORT_VIDEO_CODECS].
     *
     * A set rather than a single value because that is what the client actually knows: several bits
     * mean "pick the best of these", one bit means "I insist on this one" — and the same message
     * serves both without a mode flag.
     */
    const val CODEC_BIT_AV1 = 1
    const val CODEC_BIT_H265 = 1 shl 1
    const val CODEC_BIT_H264 = 1 shl 2
    const val ALL_CODEC_BITS = CODEC_BIT_AV1 or CODEC_BIT_H265 or CODEC_BIT_H264

    /**
     * Bit for [InputType.SET_TELEMETRY]'s `value1`: report the average per-frame encode time.
     *
     * Unknown bits are masked off by the Host, so a client asking for more than this Host produces is
     * not misread as asking for something else.
     */
    const val TELEMETRY_FLAG_ENCODE_TIME = 1

    const val CLIENT_FLAG_CLIPBOARD_TEXT = 1

    /**
     * The client understands [StreamStatus] telemetry, so the Host may send it.
     *
     * ★ Bit 1, matching the Host's `kClientStreamStatus`. Note this is **not** "send me everything
     * forever": the capability bit says the client can parse the message, while
     * [InputType.SET_TELEMETRY] says whether it currently wants the parts that cost the Host
     * something to produce.
     */
    const val CLIENT_FLAG_STREAM_STATUS = 1 shl 1

    /**
     * The client can place its overlay pointer from the Host's cursor reports.
     *
     * ★ Declaring it makes the Host send [CursorState] whenever the **system** cursor moves.
     * ★★ It is safe to declare unconditionally: this bit is one of the oldest in the Host's flag
     * list (it is present in the very first snapshot of this project), so no Host in existence
     * rejects it - unlike a newly added bit, which an older Host would refuse along with the whole
     * config.
     */
    const val CLIENT_FLAG_CURSOR_STATE = 1 shl 3

    /**
     * Says the client understands [DisplayModes] and may send
     * [InputType.SET_DISPLAY_RESOLUTION]. The Host only sends the mode report to a client that sets
     * this, so an older host keeps working with a newer client: the panel simply waits for a report
     * that never arrives, instead of the host pushing a message the client would have to guess at.
     */
    const val CLIENT_FLAG_DISPLAY_MODES = 1 shl 4

    /**
     * Says the client understands [CodecSupport] and reports which codecs it can decode with
     * [InputType.REPORT_VIDEO_CODECS] right after its [ClientConfig].
     *
     * ★ The Host only waits for that report from a client that sets this bit, and only for a short,
     * bounded moment. A client that does not set it — an older build, or the web one — connects with
     * exactly the latency it had before this feature existed.
     */
    const val CLIENT_FLAG_CODEC_SELECTION = 1 shl 5
    const val INPUT_FLAG_RELEASE = 1
    const val INPUT_FLAG_EXTENDED_KEY = 2
    const val MAX_CLIPBOARD_TEXT_SIZE = 1024 * 1024
    const val MAX_SIGNAL_VALUE_SIZE = 1024 * 1024
    const val MAX_SIGNAL_CANDIDATE_SIZE = 16 * 1024
    const val MAX_SIGNAL_METADATA_SIZE = 256
}

class ProtocolException(message: String, cause: Throwable? = null) :
    IllegalArgumentException(message, cause)

enum class VideoCodec(val wireValue: Int) {
    AV1(Protocol.CODEC_AV1),
    H265(Protocol.CODEC_H265),
    H264(Protocol.CODEC_H264),
    ;

    /** This codec's bit in a [InputType.REPORT_VIDEO_CODECS] mask. */
    val codecBit: Int
        get() = when (this) {
            AV1 -> Protocol.CODEC_BIT_AV1
            H265 -> Protocol.CODEC_BIT_H265
            H264 -> Protocol.CODEC_BIT_H264
        }

    companion object {
        internal fun fromWire(value: Int): VideoCodec = entries.firstOrNull { it.wireValue == value }
            ?: throw ProtocolException("unsupported video codec: 0x${value.toUInt().toString(16)}")

        /** Inverse of [codecBit]; null when no known codec carries that bit. */
        fun fromBit(bit: Int): VideoCodec? = entries.firstOrNull { it.codecBit == bit }

        /**
         * Human-readable form of a mask, ordered by preference (AV1 → H265 → H264) so logs and the
         * picker read the same way as the negotiation rule itself.
         */
        fun describeMask(mask: Int): String {
            val names = entries.sortedBy { it.codecBit }.filter { mask and it.codecBit != 0 }
                .map { it.name }
            return if (names.isEmpty()) "(none)" else names.joinToString("|")
        }
    }
}

enum class VideoRateControl(val wireValue: Int) {
    CBR(0),
    FIXED_QUALITY(1),
    ;

    companion object {
        internal fun fromWire(value: Int): VideoRateControl = entries.firstOrNull {
            it.wireValue == value
        } ?: throw ProtocolException("unsupported rate control: $value")
    }
}

enum class InputType(val wireValue: Int) {
    MOUSE_MOVE(1),
    MOUSE_LEFT(2),
    MOUSE_RIGHT(3),
    MOUSE_MIDDLE(4),
    MOUSE_X1(5),
    MOUSE_X2(6),
    MOUSE_WHEEL(7),
    MOUSE_HORIZONTAL_WHEEL(8),
    KEYBOARD(9),
    MOUSE_MOVE_RELATIVE(11),

    /**
     * Ask the Host to resize the display it is capturing. value1 is the width and value2 the height.
     *
     * ★ The Host applies this to the VIRTUAL display only. A physical panel's resolution belongs to
     * Windows, and the stream follows it; asking for a size there is answered with "not adjustable"
     * rather than by changing somebody's real screen. Which sizes are acceptable comes from
     * [DisplayModes] - a driver only accepts a mode it already offers.
     */
    SET_DISPLAY_RESOLUTION(14),

    /**
     * Tells the Host which codecs this client is willing to decode; `value1` is a bit mask built
     * from [Protocol.CODEC_BIT_AV1] and friends.
     *
     * ★ It has to be sent **immediately after [ClientConfig]**: the Host resolves the codec before it
     * builds the encoder, because the codec ends up baked into the encoder, the SDP and every packet
     * after it. The Host answers with [CodecSupport] and then states what it settled on in
     * [StreamHeader.codec] — this client never has to assume its offer was honoured.
     */
    REPORT_VIDEO_CODECS(15),

    /**
     * Which telemetry streams the client wants **right now**; `value1` is a bit mask built from
     * [Protocol.TELEMETRY_FLAG_ENCODE_TIME].
     *
     * ★ Unlike the `CLIENT_FLAG_*` bits in [ClientConfig], which are fixed for the whole session,
     * this is sent whenever the need changes: the performance panel turns it on when its "编码耗时"
     * line is shown and off when that line is hidden. A client that is not displaying a number should
     * not make the Host measure it, and a capability bit fixed at connect time cannot express
     * "not right now".
     *
     * ★ **Only ever sent once the Host is known to understand it.** An older Host ends the session
     * over an unrecognised input type; [StreamStatus]'s `header_size` reveals which generation the
     * Host is, and this client waits for a 24-byte one before sending anything at all.
     */
    SET_TELEMETRY(16),

    /**
     * Asks the Host to **keep** the virtual display up for the rest of this session.
     * `value1 = 1` requests it and `value1 = 0` withdraws it; `flags` must be 0.
     *
     * ★ Why the user needs this: with a physical monitor attached, the Host's `--manage-vdd` policy
     * deliberately takes the virtual display down, so the only screen it captures is the physical
     * one - a 3440x1440 desktop built for a monitor nobody is sitting in front of. When the operator
     * is away from the machine, this is how the phone asks for the virtual screen instead.
     *
     * ★★ It is a **held state, not a one-shot**: the Host re-runs its policy every two seconds and
     * would take the display straight back down, so the request suppresses that until the session
     * ends. It is scoped to the session on purpose - the Host must go back to following the physical
     * monitor once nobody is connected.
     *
     * ★★ **Only send this once [DisplayModes.virtualRequestable] is true.** An older Host ends the
     * session over an unrecognised input type, so guessing here costs the connection rather than
     * merely doing nothing - the same rule [SET_TELEMETRY] follows. The flag arrives in the
     * DisplayModes report this client already asks for.
     */
    REQUEST_VIRTUAL_DISPLAY(17),

    /**
     * Tells the Host whether the **system cursor should be part of the video frame**.
     * `value1 = 1` asks for it, `value1 = 0` asks for a picture without it; `flags` must be 0.
     *
     * ★★ The two ends must not both draw a pointer. This client normally draws its own - it walks
     * the pointer from the touches, which is what makes a headless desktop usable on a phone - and
     * a system cursor painted into the frame as well shows up as a **second** one (reported
     * 2026-09-30, visible whenever a window is dragged, because that is when DWM composites the
     * cursor into the desktop). But when the user turns the virtual pointer off, the frame has to
     * carry the real one instead: DXGI's desktop texture does not contain it.
     *
     * ★★ **Only send this once [DisplayModes.cursorCompositing] is true.** An older Host ends the
     * session over an unrecognised input type. And never send it at all as a guess - not sending it
     * leaves the Host on its historical behaviour, which is what an older client gets.
     */
    SET_CURSOR_COMPOSITING(18),

    /**
     * Subscribe to (or stop) the Host's clipboard history: `value1 = 1` subscribes, `0` withdraws;
     * `flags` and `value2` must be 0.
     *
     * ★★ Only send this once [DisplayModes.clipboardHistory] is true. An older Host ends the session
     * over an unrecognised input type, so the bit in the DisplayModes report is the permission — and
     * it is also why the capability cannot live in `ClientConfig` (an older Host rejects a config
     * with an unknown flag bit before the session even starts).
     *
     * ★ Subscribing is what makes the Host send the list; unsubscribing when the panel closes stops
     * the traffic. The Host keeps recording either way.
     */
    REQUEST_CLIPBOARD_HISTORY(19),

    /** Retired request; the wire value remains reserved and decodable, but cannot be sent. */
    REQUEST_REMOTE_UNLOCK(21),
    ;

    companion object {
        /** [REQUEST_REMOTE_UNLOCK] `value1`: the client understands the RDP method. */
        const val UNLOCK_VIA_RDP = 1

        internal fun fromWire(value: Int): InputType = entries.firstOrNull { it.wireValue == value }
            ?: throw ProtocolException("unsupported input type: $value")
    }
}

enum class SignalType(val wireValue: Int) {
    DESCRIPTION(1),
    CANDIDATE(2),
    READY(3),
    ACKNOWLEDGED(4),
    ;

    val isMarker: Boolean get() = this == READY || this == ACKNOWLEDGED

    companion object {
        internal fun fromWire(value: Int): SignalType = entries.firstOrNull { it.wireValue == value }
            ?: throw ProtocolException("unsupported signal type: $value")
    }
}

data class ClientConfig(
    val fpsNum: Int = 60,
    val fpsDen: Int = 1,
    val bitrateBps: Int = 20_000_000,
    val scalePercent: Int = 100,
    val flags: Int = Protocol.CLIENT_FLAG_CLIPBOARD_TEXT,
    val rateControl: VideoRateControl = VideoRateControl.CBR,
    val quality: Int = 0,
)

data class StreamHeader(
    val codec: VideoCodec,
    val width: Int,
    val height: Int,
    val fpsNum: Int,
    val fpsDen: Int = 1,
    val bitrateBps: Int,
    val codecProfile: Int = 0,
    val rateControl: VideoRateControl = VideoRateControl.CBR,
    val quality: Int = 0,
)

data class ClockSyncRequest(
    val sequence: UInt,
    val clientSendUs: ULong,
)

data class ClockSyncResponse(
    val sequence: UInt,
    val clientSendUs: ULong,
    val hostReceiveUs: ULong,
    val hostSendUs: ULong,
)

/**
 * Host telemetry, sent once at session start and then whenever the client is subscribed.
 *
 * [encodeTimeUs] is **null** on a Host older than 0.8.7 — that generation sends the 20-byte form of
 * the message and simply has no such field. Null is therefore "this Host cannot tell you", which is
 * a different thing from "the encode took 0 microseconds", and the UI shows them differently.
 */
data class StreamStatus(
    val mediaBitrateBps: Int,
    val pacingBitrateBps: ULong,
    val encodeTimeUs: Int?,
)

data class RemoteInputEvent(
    val type: InputType,
    val flags: Int = 0,
    val value1: Int = 0,
    val value2: Int = 0,
    val sequence: UInt = 0u,
)

data class ClipboardText(
    val text: String,
    val sequence: UInt,
)

/**
 * Host-to-client report of the sizes the client may ask for, plus whether anything can be adjusted.
 *
 * [adjustable] false means the Host is capturing a physical screen, whose resolution Windows owns -
 * the panel then explains that instead of offering sizes that would be refused.
 */
data class DisplayModes(
    val adjustable: Boolean,
    val currentWidth: Int,
    val currentHeight: Int,
    /** Width/height pairs in the order the Host wants them listed, smallest first. */
    val sizes: List<Pair<Int, Int>>,
    /**
     * The Host understands [InputType.REQUEST_VIRTUAL_DISPLAY] - i.e. it is 0.8.9 or newer.
     *
     * ★★ Load-bearing, not cosmetic: an older Host ends the session over an unrecognised input
     * type, so the "open the virtual display" entry must not be offered until this is true.
     *
     * Defaults to false so a Host that predates the flag is treated as "cannot".
     */
    val virtualRequestable: Boolean = false,
    /**
     * At least one **physical** screen is usable right now.
     *
     * ★ Together with [adjustable] this is the whole condition for offering "open the virtual
     * display": a physical screen to escape from, and no virtual screen serving yet. With neither,
     * the entry would be a no-op.
     */
    val physicalPresent: Boolean = false,
    /**
     * The Host understands [InputType.SET_CURSOR_COMPOSITING] - i.e. it is 0.8.12 or newer.
     *
     * ★★ Load-bearing: an older Host ends the session over an unrecognised input type. Defaults to
     * false so a Host that predates the flag is treated as "cannot", and no request is sent.
     */
    val cursorCompositing: Boolean = false,
    /**
     * The Host understands [InputType.REQUEST_CLIPBOARD_HISTORY] and can send
     * [CLIPBOARD_HISTORY_MAGIC] - i.e. it is 0.8.15 or newer.
     *
     * ★★ Load-bearing: an older Host ends the session over an unrecognised input type, so the
     * subscription must not be sent (and the history entry not offered) until this is true. Defaults
     * to false so a Host that predates the flag is treated as "cannot".
     */
    val clipboardHistory: Boolean = false,
    /** Legacy RDP unlock capability; no action is taken when present. */
    val remoteUnlock: Boolean = false,
)

/**
 * One entry in the Host's clipboard history.
 *
 * [timestampMs] is **wall-clock** milliseconds since the Unix epoch, not a monotonic counter: the
 * panel shows "copied at ..." and a Host restart would reset a monotonic clock to roughly zero.
 */
data class ClipboardHistoryEntry(
    val text: String,
    val timestampMs: Long,
)

/**
 * Host-to-client clipboard history, newest first.
 *
 * [sequence] is the Host's outbound counter. It is not needed to order the entries - the list is
 * already newest-first - but it lets the client drop a message that arrived out of order relative to
 * a newer one (the control channel is ordered, so this is only a guard).
 */
data class ClipboardHistory(
    val entries: List<ClipboardHistoryEntry>,
    val sequence: UInt,
)

/**
 * One screen the Host can capture.
 *
 * ★ [instanceId] is the only stable name for a screen, and it is what goes back to the Host in a
 * [SelectDisplayCodec] message. A `\\.\DISPLAYnn` or an output index would both go stale the moment
 * the sign-in screen appears or a monitor is switched off, and the Host would then capture something
 * the user did not pick.
 */
data class DisplayTarget(
    val instanceId: String,
    val description: String,
    val width: Int,
    val height: Int,
    val current: Boolean,
)

/** Host-to-client list of selectable screens. */
/**
 * Where the Host's **system** cursor is right now.
 *
 * ★ [x] and [y] are normalised to the captured output (0..65535) - the same form the overlay
 * pointer already consumes (`positionRemoteCursorFromRemote`), so placing the overlay from a report
 * needs no new geometry: it goes through the same viewport the touches do.
 *
 * ★ Sent only to a client that advertises [Protocol.CLIENT_FLAG_CURSOR_STATE], and only when the
 * position or the flags actually change.
 */
data class CursorState(
    val x: Int,
    val y: Int,
    val visible: Boolean,
    val embeddedInVideo: Boolean,
    val insideOutput: Boolean,
)
/** One codec the Host can encode; see [CodecSupport]. */
data class CodecSupportEntry(
    val codec: VideoCodec,
    /** The Host can encode this codec at all. */
    val supported: Boolean,
    /** ...and on this machine it is hardware-accelerated. */
    val hardware: Boolean,
)

/**
 * Host → Client: what the Host can encode, and which codec this session will actually use.
 *
 * ★ Unusable codecs are reported too, with [CodecSupportEntry.supported] clear. The picker can then
 * say *why* an option is unavailable instead of quietly showing a shorter list — the same reason the
 * resolution panel reports the host's raw values rather than just failing to fill itself.
 */
data class CodecSupport(
    val entries: List<CodecSupportEntry>,
    val current: VideoCodec,
) {
    /** Entries worth offering, best first, following the shared preference order. */
    val usable: List<CodecSupportEntry>
        get() = entries.filter { it.supported }
            .sortedBy { entry -> VIDEO_CODEC_ORDER.indexOf(entry.codec) }

    /** The codec that would be picked if the user chose "automatic". */
    val automatic: VideoCodec? get() = usable.firstOrNull()?.codec

    private companion object {
        val VIDEO_CODEC_ORDER = listOf(VideoCodec.AV1, VideoCodec.H265, VideoCodec.H264)
    }
}

data class DisplayTargets(
    val targets: List<DisplayTarget>,
)

data class SignalFrame(
    val type: SignalType,
    val value: String = "",
    val metadata: String = "",
)
