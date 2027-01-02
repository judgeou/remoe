package top.ozaoza.remoe.protocol

object ClientConfigCodec {
    fun encode(value: ClientConfig): ByteArray {
        validate(value)
        return littleEndianBuffer(Protocol.CLIENT_CONFIG_SIZE).apply {
            putInt(Protocol.CLIENT_CONFIG_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.CLIENT_CONFIG_SIZE)
            putInt(value.fpsNum)
            putInt(value.fpsDen)
            putInt(value.bitrateBps)
            putInt(value.scalePercent)
            putInt(value.flags)
            putInt(value.rateControl.wireValue)
            putInt(value.quality)
        }.array()
    }

    fun decode(bytes: ByteArray): ClientConfig {
        requireExactSize(bytes, Protocol.CLIENT_CONFIG_SIZE, "ClientConfig")
        val buffer = bytes.littleEndianView()
        validateHeader(buffer, Protocol.CLIENT_CONFIG_MAGIC, Protocol.CLIENT_CONFIG_SIZE, "ClientConfig")
        val value = ClientConfig(
            fpsNum = buffer.int,
            fpsDen = buffer.int,
            bitrateBps = buffer.int,
            scalePercent = buffer.int,
            flags = buffer.int,
            rateControl = VideoRateControl.fromWire(buffer.int),
            quality = buffer.int,
        )
        validate(value)
        return value
    }

    private fun validate(value: ClientConfig) {
        if (value.fpsNum !in 1..240 || value.fpsDen != 1) {
            throw ProtocolException("invalid ClientConfig frame rate")
        }
        if (value.bitrateBps !in 1_000_000..1_000_000_000) {
            throw ProtocolException("invalid ClientConfig bitrate")
        }
        // Every bit this client may set. The Host validates the same list and
        // rejects the whole ClientConfig for an unknown bit, so sending one this
        // build does not know about would lose the connection rather than
        // degrade - keep the two lists in step.
        val allowedFlags =
            Protocol.CLIENT_FLAG_CLIPBOARD_TEXT or Protocol.CLIENT_FLAG_STREAM_STATUS or
                Protocol.CLIENT_FLAG_DISPLAY_MODES or Protocol.CLIENT_FLAG_CODEC_SELECTION or
                // ★ 0.7.34: 忘了这一位的话，toClientConfig() 声明了它、而这里会把整个 Config
                //   判成非法 —— 而**单测当场拦下了**（`everyAdvertisedFlagSurvivesTheClientConfigEncoder`），
                //   这正是"加了位忘了白名单"那一族第 N 次被测试抓住（铁律 115）。
                Protocol.CLIENT_FLAG_CURSOR_STATE
        if (value.scalePercent !in 10..100 || value.flags and allowedFlags.inv() != 0) {
            throw ProtocolException("invalid ClientConfig scale or flags")
        }
        val qualityValid = when (value.rateControl) {
            VideoRateControl.CBR -> value.quality == 0
            VideoRateControl.FIXED_QUALITY -> value.quality in 1..51
        }
        if (!qualityValid) throw ProtocolException("invalid ClientConfig quality")
    }
}

object StreamHeaderCodec {
    fun encode(value: StreamHeader): ByteArray {
        validate(value)
        return littleEndianBuffer(Protocol.STREAM_HEADER_SIZE).apply {
            putInt(Protocol.STREAM_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.STREAM_HEADER_SIZE)
            putInt(value.codec.wireValue)
            putInt(value.width)
            putInt(value.height)
            putInt(value.fpsNum)
            putInt(value.fpsDen)
            putInt(value.bitrateBps)
            putInt(value.codecProfile)
            putInt(value.rateControl.wireValue)
            putInt(value.quality)
        }.array()
    }

    fun decode(bytes: ByteArray): StreamHeader {
        requireExactSize(bytes, Protocol.STREAM_HEADER_SIZE, "StreamHeader")
        val buffer = bytes.littleEndianView()
        validateHeader(buffer, Protocol.STREAM_MAGIC, Protocol.STREAM_HEADER_SIZE, "StreamHeader")
        val value = StreamHeader(
            codec = VideoCodec.fromWire(buffer.int),
            width = buffer.int,
            height = buffer.int,
            fpsNum = buffer.int,
            fpsDen = buffer.int,
            bitrateBps = buffer.int,
            codecProfile = buffer.int,
            rateControl = VideoRateControl.fromWire(buffer.int),
            quality = buffer.int,
        )
        validate(value)
        return value
    }

    private fun validate(value: StreamHeader) {
        if (value.width !in 2..16_384 || value.height !in 2..16_384 ||
            value.fpsNum < 1 || value.fpsDen != 1 || value.bitrateBps < 1_000_000
        ) {
            throw ProtocolException("invalid StreamHeader dimensions, frame rate, or bitrate")
        }
        val profileValid = when (value.codec) {
            VideoCodec.AV1 -> value.codecProfile == 0
            VideoCodec.H265 -> value.codecProfile == 0
            // ★ 0 is legitimate for H.264, not a placeholder.
            //
            // Only the software x264 encoder parses the SPS to fill this field; the hardware H.264
            // paths (NVENC / oneVPL) leave it at 0, and the host assigns it under `REMOE_X264_HOST`
            // and nowhere else. Demanding `1..0xffffff` here therefore rejected every hardware
            // H.264 session at this very line — the user saw "invalid StreamHeader codec profile or
            // rate control" and the connection dropped (2026-09-28). The upper bound still rejects
            // anything that cannot be a profile/level pair; the field is informational, so a
            // missing value must not be treated as a corrupt one.
            VideoCodec.H264 -> value.codecProfile in 0..0x00ff_ffff
        }
        val rateControlValid = when (value.rateControl) {
            VideoRateControl.CBR -> value.quality == 0
            // ★ All three codecs, not AV1 alone: the host maps this onto NVENC's CONSTQP and
            // oneVPL's ICQ from code that every codec shares (`NvencEncoder`'s constructor, the
            // shared VPL parameter block), so it can honour fixed quality for H.264 and H.265 too.
            // The AV1-only rule turned a legal session into that same protocol error the moment a
            // user picked fixed quality — the same family of mistake as the line above.
            VideoRateControl.FIXED_QUALITY -> value.quality in 1..51
        }
        if (!profileValid || !rateControlValid) {
            throw ProtocolException("invalid StreamHeader codec profile or rate control")
        }
    }
}

object StreamReadyCodec {
    fun encode(): ByteArray = littleEndianBuffer(Protocol.STREAM_READY_SIZE).apply {
        putInt(Protocol.STREAM_READY_MAGIC)
        putUnsignedShort(Protocol.VERSION)
        putUnsignedShort(Protocol.STREAM_READY_SIZE)
    }.array()

    fun decode(bytes: ByteArray) {
        requireExactSize(bytes, Protocol.STREAM_READY_SIZE, "StreamReady")
        validateHeader(
            bytes.littleEndianView(),
            Protocol.STREAM_READY_MAGIC,
            Protocol.STREAM_READY_SIZE,
            "StreamReady",
        )
    }
}

object ClockSyncCodec {
    fun encodeRequest(value: ClockSyncRequest): ByteArray =
        littleEndianBuffer(Protocol.CLOCK_SYNC_REQUEST_SIZE).apply {
            putInt(Protocol.CLOCK_SYNC_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.CLOCK_SYNC_REQUEST_SIZE)
            putUnsignedInt(value.sequence)
            putInt(0)
            putUnsignedLong(value.clientSendUs)
        }.array()

    fun decodeRequest(bytes: ByteArray): ClockSyncRequest {
        requireExactSize(bytes, Protocol.CLOCK_SYNC_REQUEST_SIZE, "ClockSyncRequest")
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.CLOCK_SYNC_MAGIC,
            Protocol.CLOCK_SYNC_REQUEST_SIZE,
            "ClockSyncRequest",
        )
        val sequence = buffer.getUnsignedIntValue()
        if (buffer.int != 0) throw ProtocolException("ClockSyncRequest reserved field is not zero")
        return ClockSyncRequest(sequence, buffer.getUnsignedLongValue())
    }

    fun encodeResponse(value: ClockSyncResponse): ByteArray =
        littleEndianBuffer(Protocol.CLOCK_SYNC_RESPONSE_SIZE).apply {
            putInt(Protocol.CLOCK_SYNC_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.CLOCK_SYNC_RESPONSE_SIZE)
            putUnsignedInt(value.sequence)
            putInt(0)
            putUnsignedLong(value.clientSendUs)
            putUnsignedLong(value.hostReceiveUs)
            putUnsignedLong(value.hostSendUs)
        }.array()

    fun decodeResponse(bytes: ByteArray): ClockSyncResponse {
        requireExactSize(bytes, Protocol.CLOCK_SYNC_RESPONSE_SIZE, "ClockSyncResponse")
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.CLOCK_SYNC_MAGIC,
            Protocol.CLOCK_SYNC_RESPONSE_SIZE,
            "ClockSyncResponse",
        )
        val sequence = buffer.getUnsignedIntValue()
        if (buffer.int != 0) throw ProtocolException("ClockSyncResponse reserved field is not zero")
        return ClockSyncResponse(
            sequence = sequence,
            clientSendUs = buffer.getUnsignedLongValue(),
            hostReceiveUs = buffer.getUnsignedLongValue(),
            hostSendUs = buffer.getUnsignedLongValue(),
        )
    }
}

object InputEventCodec {
    fun encode(value: RemoteInputEvent): ByteArray {
        if (value.type == InputType.REQUEST_REMOTE_UNLOCK) {
            throw ProtocolException("remote unlock requests are retired")
        }
        validate(value)
        return littleEndianBuffer(Protocol.INPUT_EVENT_SIZE).apply {
            putInt(Protocol.INPUT_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.INPUT_EVENT_SIZE)
            putUnsignedShort(value.type.wireValue)
            putUnsignedShort(value.flags)
            putInt(value.value1)
            putInt(value.value2)
            putUnsignedInt(value.sequence)
        }.array()
    }

    fun decode(bytes: ByteArray): RemoteInputEvent {
        requireExactSize(bytes, Protocol.INPUT_EVENT_SIZE, "InputEvent")
        val buffer = bytes.littleEndianView()
        validateHeader(buffer, Protocol.INPUT_MAGIC, Protocol.INPUT_EVENT_SIZE, "InputEvent")
        val value = RemoteInputEvent(
            type = InputType.fromWire(buffer.getUnsignedShortValue()),
            flags = buffer.getUnsignedShortValue(),
            value1 = buffer.int,
            value2 = buffer.int,
            sequence = buffer.getUnsignedIntValue(),
        )
        validate(value)
        return value
    }

    private fun validate(value: RemoteInputEvent) {
        val valid = when (value.type) {
            InputType.MOUSE_MOVE -> value.flags == 0 &&
                value.value1 in 0..65_535 && value.value2 in 0..65_535
            InputType.MOUSE_MOVE_RELATIVE -> value.flags == 0 &&
                value.value1 in -32_768..32_767 && value.value2 in -32_768..32_767
            InputType.MOUSE_LEFT, InputType.MOUSE_RIGHT, InputType.MOUSE_MIDDLE,
            InputType.MOUSE_X1, InputType.MOUSE_X2 ->
                value.flags and Protocol.INPUT_FLAG_RELEASE.inv() == 0 && value.value2 == 0
            InputType.MOUSE_WHEEL, InputType.MOUSE_HORIZONTAL_WHEEL ->
                value.flags == 0 && value.value1 in -32_768..32_767 && value.value2 == 0
            InputType.KEYBOARD ->
                value.flags and (Protocol.INPUT_FLAG_RELEASE or
                    Protocol.INPUT_FLAG_EXTENDED_KEY).inv() == 0 &&
                    value.value1 in 1..0x1ff && value.value2 == 0
            InputType.SET_DISPLAY_RESOLUTION ->
                value.flags == 0 && value.value1 in 2..16_384 && value.value2 in 2..16_384
            // ★ Outbound-only — the client sends it and the host answers with CodecSupport — **but
            // `encode()` runs this same validation on the way out**, so it has to accept what we
            // send. An earlier revision returned `false` here ("the client never receives one") and
            // broke every connection at exactly this point, with the message below.
            InputType.REPORT_VIDEO_CODECS ->
                value.flags == 0 && value.value2 == 0 &&
                    value.value1 and Protocol.ALL_CODEC_BITS.inv() == 0
            // ★ Outbound-only too — and this one is the sharper version of the same lesson: `encode()`
            // runs this validation on the way out, so returning `false` here would stop the client
            // from ever sending a subscription it is entitled to send. The bounds are still checked;
            // what matters is that the shape is one this client can legally *produce*.
            InputType.SET_TELEMETRY ->
                value.flags == 0 && value.value2 == 0 &&
                    value.value1 and Protocol.TELEMETRY_FLAG_ENCODE_TIME.inv() == 0
            // ★ 0.7.31: outbound-only, the same lesson as the two cases above — `encode()` runs this
            // validation on the way out, so answering `false` here would stop the client from ever
            // sending a request it is entitled to send. value1 is 1 (keep the virtual display up) or
            // 0 (withdraw); value2 is reserved and must be zero, so a future field cannot be added
            // here without this check being revisited.
            InputType.REQUEST_VIRTUAL_DISPLAY ->
                value.flags == 0 && value.value2 == 0 &&
                    (value.value1 == 0 || value.value1 == 1)
            // ★ 0.7.33: outbound-only, same lesson again — `encode()` validates on the way out, so
            // answering `false` would stop the client from sending a request it is entitled to send.
            InputType.SET_CURSOR_COMPOSITING ->
                value.flags == 0 && value.value2 == 0 &&
                    (value.value1 == 0 || value.value1 == 1)
            // ★ 0.7.45: outbound-only, same lesson again — `encode()` validates on the way out, so
            // answering `false` would stop the client from subscribing. value1 is 1 (subscribe) or 0
            // (withdraw); value2 is reserved and must be zero.
            InputType.REQUEST_CLIPBOARD_HISTORY ->
                value.flags == 0 && value.value2 == 0 &&
                    (value.value1 == 0 || value.value1 == 1)
            // A retired request remains decodable; encode() rejects it before validation.
            InputType.REQUEST_REMOTE_UNLOCK ->
                value.flags == 0 && value.value2 == 0 &&
                    value.value1 and InputType.UNLOCK_VIA_RDP.inv() == 0 &&
                    value.value1 != 0
        }
        if (!valid) throw ProtocolException("invalid input event fields or reserved flags")
    }
}

/**
 * Host telemetry: the encoder's current targets, and (on Host 0.8.7+) the per-frame encode time.
 *
 * ★ **Deliberately not built on [validateHeader].** That helper requires the header size to match a
 * single expected value, and this message legitimately arrives in two sizes: a Host older than 0.8.7
 * sends 20 bytes and has no encode-time field at all. That is not a malformed frame — it is how this
 * client tells the two generations apart, and the distinction is what keeps [InputType.SET_TELEMETRY]
 * from ever being sent to a Host that would end the session over it.
 */
object StreamStatusCodec {
    fun decode(bytes: ByteArray): StreamStatus {
        if (bytes.size < Protocol.STREAM_STATUS_SIZE_LEGACY) {
            throw ProtocolException("truncated stream status message")
        }
        val buffer = bytes.littleEndianView()
        val magic = buffer.int
        val version = buffer.getUnsignedShortValue()
        val headerSize = buffer.getUnsignedShortValue()
        if (magic != Protocol.STREAM_STATUS_MAGIC || version != Protocol.VERSION) {
            throw ProtocolException("invalid stream status magic or version")
        }
        if (headerSize != Protocol.STREAM_STATUS_SIZE_LEGACY &&
            headerSize != Protocol.STREAM_STATUS_SIZE
        ) {
            throw ProtocolException("unexpected stream status header size: $headerSize")
        }
        // The frame must actually carry what its own header claims, or the fields below would be read
        // out of whatever happens to follow in the buffer.
        if (bytes.size < headerSize) {
            throw ProtocolException("stream status frame shorter than its header size")
        }
        val mediaBitrateBps = buffer.int
        val pacingBitrateBps = buffer.getUnsignedLongValue()
        val encodeTimeUs = if (headerSize >= Protocol.STREAM_STATUS_SIZE) buffer.int else null
        return StreamStatus(
            mediaBitrateBps = mediaBitrateBps,
            pacingBitrateBps = pacingBitrateBps,
            encodeTimeUs = encodeTimeUs,
        )
    }
}

object TextInputCodec {
    /**
     * Client-to-host UTF-8 text input. The Host emits [backspaces] VK_BACK presses and then injects
     * the payload with SendInput(KEYEVENTF_UNICODE), so characters the scancode path cannot express
     * (CJK, emoji) still reach the focused control.
     */
    fun encode(backspaces: Int, text: String, sequence: UInt): ByteArray {
        if (backspaces < 0 || backspaces > 4096) {
            throw ProtocolException("invalid text input backspace count")
        }
        val payload = encodeUtf8(text)
        if (payload.size > Protocol.MAX_TEXT_INPUT_SIZE) {
            throw ProtocolException("text input exceeds 64 KiB")
        }
        return littleEndianBuffer(Protocol.TEXT_INPUT_HEADER_SIZE + payload.size).apply {
            putInt(Protocol.TEXT_INPUT_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.TEXT_INPUT_HEADER_SIZE)
            putInt(backspaces)
            putInt(payload.size)
            putUnsignedInt(sequence)
            put(payload)
        }.array()
    }
}

object ClipboardCodec {
    fun encode(value: ClipboardText): ByteArray {
        val payload = encodeUtf8(value.text)
        if (payload.size > Protocol.MAX_CLIPBOARD_TEXT_SIZE) {
            throw ProtocolException("clipboard text exceeds 1 MiB")
        }
        return littleEndianBuffer(Protocol.CLIPBOARD_HEADER_SIZE + payload.size).apply {
            putInt(Protocol.CLIPBOARD_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.CLIPBOARD_HEADER_SIZE)
            putInt(payload.size)
            putUnsignedInt(value.sequence)
            put(payload)
        }.array()
    }

    fun decode(bytes: ByteArray): ClipboardText {
        if (bytes.size < Protocol.CLIPBOARD_HEADER_SIZE) {
            throw ProtocolException("truncated clipboard message")
        }
        val buffer = bytes.littleEndianView()
        validateHeader(buffer, Protocol.CLIPBOARD_MAGIC, Protocol.CLIPBOARD_HEADER_SIZE, "Clipboard")
        val payloadSize = buffer.int
        if (payloadSize < 0 || payloadSize > Protocol.MAX_CLIPBOARD_TEXT_SIZE ||
            bytes.size != Protocol.CLIPBOARD_HEADER_SIZE + payloadSize
        ) {
            throw ProtocolException("invalid clipboard payload size")
        }
        val sequence = buffer.getUnsignedIntValue()
        return ClipboardText(
            text = decodeUtf8(
                bytes,
                Protocol.CLIPBOARD_HEADER_SIZE,
                payloadSize,
                "clipboard text",
            ),
            sequence = sequence,
        )
    }
}

/**
 * Host-to-client report of the resolutions the Host will accept.
 *
 * Only a Host that saw [Protocol.CLIENT_FLAG_DISPLAY_MODES] sends this, so an older Host never
 * produces a message this decoder would have to reject.
 */
object DisplayModesCodec {
    /** One width/height pair, both 32-bit little-endian. */
    private const val ENTRY_SIZE = 8
    private const val MAX_MODES = 256

    fun decode(bytes: ByteArray): DisplayModes {
        if (bytes.size < Protocol.DISPLAY_MODES_HEADER_SIZE) {
            throw ProtocolException("truncated display modes message")
        }
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.DISPLAY_MODES_MAGIC,
            Protocol.DISPLAY_MODES_HEADER_SIZE,
            "DisplayModes",
        )
        val flags = buffer.int
        val currentWidth = buffer.int
        val currentHeight = buffer.int
        val count = buffer.int
        // The payload length is part of the message, so a mismatch means the
        // frame was truncated or built wrongly - refuse it rather than reading
        // whatever happens to follow in the buffer.
        if (count !in 0..MAX_MODES ||
            bytes.size != Protocol.DISPLAY_MODES_HEADER_SIZE + count * ENTRY_SIZE
        ) {
            throw ProtocolException("invalid display modes count")
        }
        val sizes = ArrayList<Pair<Int, Int>>(count)
        repeat(count) {
            val width = buffer.int
            val height = buffer.int
            if (width <= 0 || height <= 0) {
                throw ProtocolException("invalid display mode entry")
            }
            sizes += width to height
        }
        return DisplayModes(
            adjustable = flags and Protocol.DISPLAY_MODE_FLAG_ADJUSTABLE != 0,
            currentWidth = currentWidth,
            currentHeight = currentHeight,
            sizes = sizes,
            virtualRequestable = flags and Protocol.DISPLAY_MODE_FLAG_VIRTUAL_REQUEST != 0,
            physicalPresent = flags and Protocol.DISPLAY_MODE_FLAG_PHYSICAL_PRESENT != 0,
            cursorCompositing = flags and Protocol.DISPLAY_MODE_FLAG_CURSOR_COMPOSITING != 0,
            clipboardHistory = flags and Protocol.DISPLAY_MODE_FLAG_CLIPBOARD_HISTORY != 0,
            remoteUnlock = flags and Protocol.DISPLAY_MODE_FLAG_REMOTE_UNLOCK != 0,
        )
    }
}


/**
 * Host → client clipboard history.
 *
 * Wire shape, newest first:
 *
 * ```
 * [u32 magic][u16 version][u16 header_size][u32 payload_size][u32 entry_count][u32 sequence]
 * then per entry: [u32 text_size][u64 timestamp_ms][text_size bytes of UTF-8]
 * ```
 *
 * ★ `entry_count` is checked against what `payload_size` can actually hold **before** the loop, and
 * every entry is checked against the remaining bytes. A forged count must not be able to make the
 * decoder read past the buffer or spin.
 */
object ClipboardHistoryCodec {
    private const val ENTRY_HEADER_SIZE = 4 + 8

    fun decode(bytes: ByteArray): ClipboardHistory {
        if (bytes.size < Protocol.CLIPBOARD_HISTORY_HEADER_SIZE) {
            throw ProtocolException("truncated clipboard history message")
        }
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.CLIPBOARD_HISTORY_MAGIC,
            Protocol.CLIPBOARD_HISTORY_HEADER_SIZE,
            "ClipboardHistory",
        )
        val payloadSize = buffer.int
        val entryCount = buffer.int
        val sequence = buffer.getUnsignedIntValue()
        if (payloadSize < 0 || payloadSize > Protocol.MAX_CLIPBOARD_HISTORY_BYTES ||
            entryCount < 0 || entryCount > Protocol.MAX_CLIPBOARD_HISTORY_ENTRIES ||
            bytes.size != Protocol.CLIPBOARD_HISTORY_HEADER_SIZE + payloadSize ||
            entryCount > payloadSize / ENTRY_HEADER_SIZE
        ) {
            throw ProtocolException("invalid clipboard history header")
        }
        val entries = ArrayList<ClipboardHistoryEntry>(entryCount)
        repeat(entryCount) {
            if (buffer.remaining() < ENTRY_HEADER_SIZE) {
                throw ProtocolException("truncated clipboard history entry")
            }
            val textSize = buffer.int
            val timestampMs = buffer.long
            if (textSize < 0 || textSize > Protocol.MAX_CLIPBOARD_HISTORY_BYTES ||
                buffer.remaining() < textSize
            ) {
                throw ProtocolException("invalid clipboard history entry size")
            }
            val text = ByteArray(textSize).also(buffer::get)
            entries += ClipboardHistoryEntry(
                text = decodeUtf8(text, 0, text.size, "clipboard history entry"),
                timestampMs = timestampMs,
            )
        }
        if (buffer.hasRemaining()) {
            throw ProtocolException("trailing bytes in clipboard history")
        }
        return ClipboardHistory(entries = entries, sequence = sequence)
    }
}

/**
 * Client-to-host: switch which screen the Host captures.
 *
 * The payload is the device instance id taken verbatim from a [DisplayTarget] - never an index and
 * never a `\\.\DISPLAYnn`, both of which go stale as soon as the topology changes.
 */
object CodecSupportCodec {
    fun decode(bytes: ByteArray): CodecSupport {
        if (bytes.size < Protocol.CODEC_SUPPORT_HEADER_SIZE) {
            throw ProtocolException("truncated codec support message")
        }
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.CODEC_SUPPORT_MAGIC,
            Protocol.CODEC_SUPPORT_HEADER_SIZE,
            "CodecSupport",
        )
        val count = buffer.int
        val current = buffer.int
        // The length is part of the message, so a mismatch means a truncated or mis-built frame —
        // refuse it instead of reading whatever follows in the buffer.
        if (count !in 0..Protocol.MAX_CODEC_SUPPORT_ENTRIES ||
            bytes.size != Protocol.CODEC_SUPPORT_HEADER_SIZE +
                count * Protocol.CODEC_SUPPORT_ENTRY_SIZE
        ) {
            throw ProtocolException("invalid codec support count: $count")
        }
        val entries = ArrayList<CodecSupportEntry>(count)
        repeat(count) {
            val codec = VideoCodec.fromWire(buffer.int)
            val flags = buffer.int
            entries += CodecSupportEntry(
                codec = codec,
                supported = flags and Protocol.CODEC_SUPPORT_FLAG_SUPPORTED != 0,
                hardware = flags and Protocol.CODEC_SUPPORT_FLAG_HARDWARE != 0,
            )
        }
        return CodecSupport(entries = entries, current = VideoCodec.fromWire(current))
    }
}

object SelectDisplayCodec {
    fun encode(instanceId: String): ByteArray {
        val payload = encodeUtf8(instanceId)
        if (payload.isEmpty() || payload.size > Protocol.MAX_DISPLAY_INSTANCE_ID_SIZE) {
            throw ProtocolException("invalid display instance id length")
        }
        return littleEndianBuffer(Protocol.SELECT_DISPLAY_HEADER_SIZE + payload.size).apply {
            putInt(Protocol.SELECT_DISPLAY_MAGIC)
            putUnsignedShort(Protocol.VERSION)
            putUnsignedShort(Protocol.SELECT_DISPLAY_HEADER_SIZE)
            putInt(payload.size)
            putInt(0) // sequence, unused for now
            put(payload)
        }.array()
    }
}

/**
 * Host-to-client: the screens that may be selected.
 *
 * Entries are variable length (each carries two UTF-8 strings), so the payload is walked front to
 * back and anything that does not line up exactly is refused - a truncated frame must never be read
 * past its end.
 */
/**
 * Host-to-client: where the **system** cursor is.
 *
 * ★ The coordinates arrive normalised to the captured output (0..65535), which is exactly the form
 * the overlay pointer already consumes (`positionRemoteCursorFromRemote`) - so nothing new has to be
 * invented about geometry: the overlay goes through the same viewport the touches do.
 *
 * ★ Only a client that advertised `CLIENT_FLAG_CURSOR_STATE` ever receives one, and the Host sends
 * nothing while the position and the flags are unchanged.
 *
 * ★★ This codec has to exist before the flag is advertised: an unrecognised magic used to fall
 * through to the StreamHeader branch and be reported as an invalid control message, which **drops
 * the session**. Adding the parser first is what makes declaring the flag safe.
 */
object CursorStateCodec {
    fun decode(bytes: ByteArray): CursorState {
        if (bytes.size < Protocol.CURSOR_STATE_SIZE) {
            throw ProtocolException("truncated cursor state message")
        }
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.CURSOR_STATE_MAGIC,
            Protocol.CURSOR_STATE_SIZE,
            "CursorState",
        )
        val flags = buffer.int
        // ★ 16 位的量程存在 32 位字段里：越界只可能来自一个坏掉的对端。夹住比丢消息好 ——
        //   位置差一点总比"光标不动了、还不知道为什么"强。
        val x = buffer.int.coerceIn(0, 65_535)
        val y = buffer.int.coerceIn(0, 65_535)
        return CursorState(
            x = x,
            y = y,
            visible = flags and Protocol.CURSOR_FLAG_VISIBLE != 0,
            embeddedInVideo = flags and Protocol.CURSOR_FLAG_EMBEDDED_IN_VIDEO != 0,
            insideOutput = flags and Protocol.CURSOR_FLAG_INSIDE_OUTPUT != 0,
        )
    }
}

object DisplayTargetsCodec {
    private const val MAX_TARGETS = 64
    private const val MAX_DESCRIPTION_SIZE = 256

    fun decode(bytes: ByteArray): DisplayTargets {
        if (bytes.size < Protocol.DISPLAY_TARGETS_HEADER_SIZE) {
            throw ProtocolException("truncated display targets message")
        }
        val buffer = bytes.littleEndianView()
        validateHeader(
            buffer,
            Protocol.DISPLAY_TARGETS_MAGIC,
            Protocol.DISPLAY_TARGETS_HEADER_SIZE,
            "DisplayTargets",
        )
        val count = buffer.int
        if (count < 0 || count > MAX_TARGETS) {
            throw ProtocolException("invalid display target count")
        }
        val targets = ArrayList<DisplayTarget>(count)
        repeat(count) {
            if (buffer.remaining() < Protocol.DISPLAY_TARGET_ENTRY_SIZE) {
                throw ProtocolException("truncated display target entry")
            }
            val instanceSize = buffer.int
            val descriptionSize = buffer.int
            val width = buffer.int
            val height = buffer.int
            val flags = buffer.int
            if (instanceSize !in 1..Protocol.MAX_DISPLAY_INSTANCE_ID_SIZE ||
                descriptionSize !in 0..MAX_DESCRIPTION_SIZE ||
                width <= 0 || height <= 0 ||
                buffer.remaining() < instanceSize + descriptionSize
            ) {
                throw ProtocolException("invalid display target entry")
            }
            val instanceBytes = ByteArray(instanceSize)
            buffer.get(instanceBytes)
            val descriptionBytes = ByteArray(descriptionSize)
            buffer.get(descriptionBytes)
            targets += DisplayTarget(
                instanceId = decodeUtf8(
                    instanceBytes, 0, instanceSize, "display instance id",
                ),
                description = decodeUtf8(
                    descriptionBytes, 0, descriptionSize, "display description",
                ),
                width = width,
                height = height,
                current = flags and Protocol.DISPLAY_TARGET_FLAG_CURRENT != 0,
            )
        }
        return DisplayTargets(targets)
    }
}
