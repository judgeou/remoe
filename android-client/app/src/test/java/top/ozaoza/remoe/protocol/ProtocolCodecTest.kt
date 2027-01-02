package top.ozaoza.remoe.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class ProtocolCodecTest {
    @Test
    fun clientConfigMatchesWebGoldenBytes() {
        val cbr = ClientConfig(
            fpsNum = 90,
            bitrateBps = 25_000_000,
            scalePercent = 75,
        )
        assertArrayEquals(
            hex("524d43460b0024005a0000000100000040787d014b000000010000000000000000000000"),
            ClientConfigCodec.encode(cbr),
        )
        assertEquals(cbr, ClientConfigCodec.decode(ClientConfigCodec.encode(cbr)))

        val fixedQuality = ClientConfig(
            fpsNum = 60,
            bitrateBps = 40_000_000,
            scalePercent = 100,
            rateControl = VideoRateControl.FIXED_QUALITY,
            quality = 24,
        )
        assertArrayEquals(
            hex("524d43460b0024003c00000001000000005a620264000000010000000100000018000000"),
            ClientConfigCodec.encode(fixedQuality),
        )
        assertEquals(fixedQuality, ClientConfigCodec.decode(ClientConfigCodec.encode(fixedQuality)))
    }

    @Test
    fun clientConfigRejectsBadHeadersReservedFlagsAndRateControl() {
        val valid = ClientConfigCodec.encode(ClientConfig())
        assertProtocolFailure(valid.copyOf(35)) { ClientConfigCodec.decode(it) }
        assertProtocolFailure(valid.mutatedU16(4, 10)) { ClientConfigCodec.decode(it) }
        assertProtocolFailure(valid.mutatedU16(6, 35)) { ClientConfigCodec.decode(it) }
        // ★ Flags. Bit 1 used to be free and this line used it to prove the whitelist works; it is
        //   `CLIENT_FLAG_STREAM_STATUS` now, so the test moved to a bit nothing claims. When this
        //   line fails again it will be because that bit got taken too — which is exactly the reminder
        //   it exists to give, and it must move again rather than be deleted.
        assertProtocolFailure(valid.mutatedInt(24, 1 shl 7)) { ClientConfigCodec.decode(it) }
        assertProtocolFailure(valid.mutatedInt(28, 2)) { ClientConfigCodec.decode(it) }
        assertProtocolFailure(valid.mutatedInt(32, 1)) { ClientConfigCodec.decode(it) }
    }

    @Test
    fun streamHeadersMatchAv1AndH264GoldenBytes() {
        val av1 = StreamHeader(
            codec = VideoCodec.AV1,
            width = 1920,
            height = 1080,
            fpsNum = 60,
            bitrateBps = 20_000_000,
        )
        val av1Golden = hex(
            "524d4f450b002c004156303180070000380400003c00000001000000002d3101" +
                "000000000000000000000000",
        )
        assertArrayEquals(av1Golden, StreamHeaderCodec.encode(av1))
        assertEquals(av1, StreamHeaderCodec.decode(av1Golden))

        val h264 = StreamHeader(
            codec = VideoCodec.H264,
            width = 1280,
            height = 720,
            fpsNum = 30,
            bitrateBps = 8_000_000,
            codecProfile = 0x42e02a,
        )
        val h264Golden = hex(
            "524d4f450b002c004832363400050000d00200001e0000000100000000127a00" +
                "2ae042000000000000000000",
        )
        assertArrayEquals(h264Golden, StreamHeaderCodec.encode(h264))
        assertEquals(h264, StreamHeaderCodec.decode(h264Golden))
    }

    @Test
    fun streamHeaderRejectsUnsupportedOrInconsistentValues() {
        val valid = StreamHeaderCodec.encode(
            StreamHeader(VideoCodec.AV1, 1920, 1080, 60, bitrateBps = 20_000_000),
        )
        assertProtocolFailure(valid.mutatedInt(0, 0)) { StreamHeaderCodec.decode(it) }
        assertProtocolFailure(valid.mutatedInt(8, 0x30395056)) { StreamHeaderCodec.decode(it) }
        assertProtocolFailure(valid.mutatedInt(12, 1)) { StreamHeaderCodec.decode(it) }
        assertProtocolFailure(valid.mutatedInt(32, 1)) { StreamHeaderCodec.decode(it) }
        assertProtocolFailure(valid.mutatedInt(36, 2)) { StreamHeaderCodec.decode(it) }

        val h264 = StreamHeaderCodec.encode(
            StreamHeader(
                VideoCodec.H264,
                1280,
                720,
                30,
                bitrateBps = 8_000_000,
                codecProfile = 0x42e02a,
            ),
        )
        // ★ This used to be asserted as a failure, and that assertion was protecting the bug:
        // H.264 + fixed quality is perfectly legal (the host sets NVENC CONSTQP for every codec),
        // so the old rate-control rule was wrong, not the message. Re-pointed at a value that is
        // genuinely invalid — fixed quality with no quality to apply.
        assertEquals(
            VideoRateControl.FIXED_QUALITY,
            StreamHeaderCodec.decode(h264.mutatedInt(36, 1).mutatedInt(40, 24)).rateControl,
        )
        assertProtocolFailure(h264.mutatedInt(36, 1)) { StreamHeaderCodec.decode(it) }
    }

    /**
     * ★ Regression test for a real outage (2026-09-28): "invalid StreamHeader codec profile or rate
     * control" on every H.264 connection.
     *
     * The host assigns `StreamHeader.codec_profile` **only** under `REMOE_X264_HOST`; the hardware
     * H.264 paths leave it at 0, exactly as AV1 and HEVC do. This validator demanded `1..0xffffff`
     * for H.264, so it rejected a message the other end is known to send — which is a bug in the
     * rule, never in the message.
     *
     * The headers below are built the way the host builds them. That is the whole point: a rule
     * that rejects the peer's real output cannot be reasoned about from the rule alone.
     */
    @Test
    fun streamHeaderAcceptsTheHeadersTheHostActuallySends() {
        for (codec in listOf(VideoCodec.AV1, VideoCodec.H265, VideoCodec.H264)) {
            val fromHost = StreamHeader(
                codec = codec,
                width = 2560,
                height = 1440,
                fpsNum = 60,
                bitrateBps = 20_000_000,
                codecProfile = 0,
                rateControl = VideoRateControl.CBR,
                quality = 0,
            )
            assertEquals(fromHost, StreamHeaderCodec.decode(StreamHeaderCodec.encode(fromHost)))
        }

        // Fixed quality is not an AV1-only feature either: the host maps it onto NVENC's CONSTQP and
        // oneVPL's ICQ from code all three codecs share.
        for (codec in listOf(VideoCodec.AV1, VideoCodec.H265, VideoCodec.H264)) {
            val fixedQuality = StreamHeader(
                codec = codec,
                width = 2560,
                height = 1440,
                fpsNum = 60,
                bitrateBps = 20_000_000,
                codecProfile = 0,
                rateControl = VideoRateControl.FIXED_QUALITY,
                quality = 28,
            )
            assertEquals(
                fixedQuality,
                StreamHeaderCodec.decode(StreamHeaderCodec.encode(fixedQuality)),
            )
        }

        // The guards that remain: a profile too wide to be a profile/level pair, and fixed quality
        // without a quality value. Relaxing a rule is not the same as dropping it.
        expectProtocolFailure {
            StreamHeaderCodec.encode(
                StreamHeader(
                    codec = VideoCodec.H264,
                    width = 1280,
                    height = 720,
                    fpsNum = 30,
                    bitrateBps = 8_000_000,
                    codecProfile = 0x0100_0000,
                ),
            )
        }
        expectProtocolFailure {
            StreamHeaderCodec.encode(
                StreamHeader(
                    codec = VideoCodec.H264,
                    width = 1280,
                    height = 720,
                    fpsNum = 30,
                    bitrateBps = 8_000_000,
                    rateControl = VideoRateControl.FIXED_QUALITY,
                    quality = 0,
                ),
            )
        }
    }

    @Test
    fun streamReadyAndClockSyncMatchPackedGoldenBytes() {
        val ready = hex("535244590b000800")
        assertArrayEquals(ready, StreamReadyCodec.encode())
        StreamReadyCodec.decode(ready)
        assertProtocolFailure(ready.mutatedU16(4, 12)) { StreamReadyCodec.decode(it) }

        val request = ClockSyncRequest(0x89abcdefu, 0x0123456789abcdefuL)
        val requestGolden = hex("43434c4b0b001800efcdab8900000000efcdab8967452301")
        assertArrayEquals(requestGolden, ClockSyncCodec.encodeRequest(request))
        assertEquals(request, ClockSyncCodec.decodeRequest(requestGolden))

        val response = ClockSyncResponse(
            sequence = 0x89abcdefu,
            clientSendUs = 0x0123456789abcdefuL,
            hostReceiveUs = 0x1112131415161718uL,
            hostSendUs = 0xf1f2f3f4f5f6f7f8uL,
        )
        val responseGolden = hex(
            "43434c4b0b002800efcdab8900000000efcdab8967452301" +
                "1817161514131211f8f7f6f5f4f3f2f1",
        )
        assertArrayEquals(responseGolden, ClockSyncCodec.encodeResponse(response))
        assertEquals(response, ClockSyncCodec.decodeResponse(responseGolden))
        assertProtocolFailure(responseGolden.mutatedInt(12, 1)) {
            ClockSyncCodec.decodeResponse(it)
        }
    }

    @Test
    fun inputEventPreservesSignedValuesAndUnsignedSequence() {
        val event = RemoteInputEvent(
            type = InputType.MOUSE_WHEEL,
            value1 = -120,
            sequence = UInt.MAX_VALUE,
        )
        val golden = hex("494e50540b0018000700000088ffffff00000000ffffffff")
        assertArrayEquals(golden, InputEventCodec.encode(event))
        assertEquals(event, InputEventCodec.decode(golden))

        val keyboard = RemoteInputEvent(
            type = InputType.KEYBOARD,
            flags = Protocol.INPUT_FLAG_RELEASE or Protocol.INPUT_FLAG_EXTENDED_KEY,
            value1 = 0x4b,
            sequence = 17u,
        )
        assertEquals(keyboard, InputEventCodec.decode(InputEventCodec.encode(keyboard)))
        assertProtocolFailure(InputEventCodec.encode(keyboard).mutatedU16(10, 4)) {
            InputEventCodec.decode(it)
        }
        assertProtocolFailure(golden.mutatedU16(8, 10)) { InputEventCodec.decode(it) }
    }

    @Test
    fun retiredUnlockInputRemainsDecodableButCannotBeEncoded() {
        val golden = hex("494e50540b00180015000000010000000000000007000000")
        val request = InputEventCodec.decode(golden)
        assertEquals(InputType.REQUEST_REMOTE_UNLOCK, request.type)
        assertEquals(1, request.value1)
        expectProtocolFailure { InputEventCodec.encode(request) }
        assertProtocolFailure(golden.mutatedU16(8, 22)) { InputEventCodec.decode(it) }
    }

    @Test
    fun clipboardMatchesUtf8GoldenAndRejectsMalformedFrames() {
        val value = ClipboardText("remoe 剪贴板 🚀", 23u)
        val golden = hex(
            "434c49500b0010001400000017000000" +
                "72656d6f6520e589aae8b4b4e69dbf20f09f9a80",
        )
        assertArrayEquals(golden, ClipboardCodec.encode(value))
        assertEquals(value, ClipboardCodec.decode(golden))
        assertProtocolFailure(golden.copyOf(15)) { ClipboardCodec.decode(it) }
        assertProtocolFailure(golden.copyOf(golden.size - 1)) { ClipboardCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(8, Protocol.MAX_CLIPBOARD_TEXT_SIZE + 1)) {
            ClipboardCodec.decode(it)
        }

        val malformedUtf8 = ClipboardCodec.encode(ClipboardText("xx", 1u)).apply {
            this[16] = 0xc3.toByte()
            this[17] = 0x28
        }
        assertProtocolFailure(malformedUtf8) { ClipboardCodec.decode(it) }
        val maximum = ClipboardCodec.encode(
            ClipboardText("x".repeat(Protocol.MAX_CLIPBOARD_TEXT_SIZE), UInt.MAX_VALUE),
        )
        assertEquals(
            Protocol.MAX_CLIPBOARD_TEXT_SIZE,
            ClipboardCodec.decode(maximum).text.length,
        )
        expectProtocolFailure {
            ClipboardCodec.encode(ClipboardText("🚀".repeat(262_145), 0u))
        }
    }

    @Test
    fun signalFramesMatchGoldenAndBufferSplitOrMergedInput() {
        val description = SignalFrame(SignalType.DESCRIPTION, "sdp-value", "answer")
        val golden = hex(
            "57524d530b001400010000000900000006000000" +
                "7364702d76616c7565616e73776572",
        )
        assertArrayEquals(golden, SignalFrameCodec.encode(description))

        val split = SignalFrameBuffer()
        assertTrue(split.push(golden.copyOfRange(0, 7)).isEmpty())
        assertTrue(split.push(golden.copyOfRange(7, 22)).isEmpty())
        assertEquals(listOf(description), split.push(golden.copyOfRange(22, golden.size)))

        val ready = SignalFrameCodec.encode(SignalFrame(SignalType.READY))
        val candidate = SignalFrameCodec.encode(
            SignalFrame(SignalType.CANDIDATE, "candidate:1 1 UDP 1 127.0.0.1 9 typ host", "0"),
        )
        assertEquals(
            listOf(SignalFrame(SignalType.READY), SignalFrameCodec.decodeFrame(candidate)),
            SignalFrameBuffer().push(ready + candidate),
        )
    }

    @Test
    fun signalBufferRejectsInvalidHeadersLengthsMarkersAndUtf8() {
        val valid = SignalFrameCodec.encode(SignalFrame(SignalType.DESCRIPTION, "offer", "offer"))
        assertProtocolFailure(valid.mutatedU16(4, 10)) { SignalFrameBuffer().push(it) }
        assertProtocolFailure(valid.mutatedU16(6, 19)) { SignalFrameBuffer().push(it) }
        assertProtocolFailure(valid.mutatedU16(10, 1)) { SignalFrameBuffer().push(it) }
        assertProtocolFailure(valid.mutatedU16(8, 5)) { SignalFrameBuffer().push(it) }
        assertProtocolFailure(valid.mutatedInt(12, Protocol.MAX_SIGNAL_VALUE_SIZE + 1)) {
            SignalFrameBuffer().push(it)
        }

        val marker = SignalFrameCodec.encode(SignalFrame(SignalType.READY))
        assertProtocolFailure(marker.mutatedInt(12, 1)) { SignalFrameBuffer().push(it) }

        val invalidUtf8 = SignalFrameCodec.encode(
            SignalFrame(SignalType.CANDIDATE, "xx", "0"),
        ).apply {
            this[20] = 0xc3.toByte()
            this[21] = 0x28
        }
        assertProtocolFailure(invalidUtf8) { SignalFrameBuffer().push(it) }
    }

    @Test
    fun displayModesDecodeAcceptsTheHostListAndRejectsMalformedFrames() {
        // magic + version + header size + flags(adjustable) + 1920x1080 + count 2,
        // then 1280x720 and 1920x1080 as width/height pairs.
        val golden = hex(
            "524d4f440b00180001000000800700003804000002000000" +
                "00050000d0020000" +
                "8007000038040000",
        )
        val decoded = DisplayModesCodec.decode(golden)
        assertEquals(
            DisplayModes(
                adjustable = true,
                currentWidth = 1920,
                currentHeight = 1080,
                sizes = listOf(1280 to 720, 1920 to 1080),
            ),
            decoded,
        )

        assertProtocolFailure(golden.copyOf(23)) { DisplayModesCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(0, 0)) { DisplayModesCodec.decode(it) }
        assertProtocolFailure(golden.mutatedU16(4, 12)) { DisplayModesCodec.decode(it) }
        // A count that disagrees with the payload length must be refused rather
        // than reading past the end of the frame.
        assertProtocolFailure(golden.mutatedInt(20, 3)) { DisplayModesCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(20, 300)) { DisplayModesCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(24, 0)) { DisplayModesCodec.decode(it) }

        // No adjustable flag and no list: the answer for a host capturing a physical screen.
        val notAdjustable = hex("524d4f440b00180000000000800700003804000000000000")
        assertEquals(
            DisplayModes(
                adjustable = false,
                currentWidth = 1920,
                currentHeight = 1080,
                sizes = emptyList(),
            ),
            DisplayModesCodec.decode(notAdjustable),
        )

        // ★ 0.7.31: the two new flags. Hosts from 0.8.9 set virtualRequest unconditionally;
        // physicalPresent tracks whether a real screen is usable right now.
        //
        // Both are load-bearing and neither fails loudly if it is dropped here: losing
        // virtualRequest hides the "open the virtual display" entry for ever (and sending it to a
        // host that never announced it ends the session), losing physicalPresent leaves the entry
        // offered where it can only do nothing.
        val allFlags = hex("524d4f440b00180007000000800700003804000000000000")
        assertEquals(
            DisplayModes(
                adjustable = true,
                currentWidth = 1920,
                currentHeight = 1080,
                sizes = emptyList(),
                virtualRequestable = true,
                physicalPresent = true,
            ),
            DisplayModesCodec.decode(allFlags),
        )

        // virtualRequest alone: a host that can open the virtual display while no physical screen
        // is present (the entry stays hidden in that case, but the bit must still be read).
        val requestOnly = hex("524d4f440b00180002000000800700003804000000000000")
        assertEquals(
            DisplayModes(
                adjustable = false,
                currentWidth = 1920,
                currentHeight = 1080,
                sizes = emptyList(),
                virtualRequestable = true,
                physicalPresent = false,
            ),
            DisplayModesCodec.decode(requestOnly),
        )
    }

    @Test
    fun displayModesStillDecodesRetiredUnlockCapability() {
        val golden = hex("524d4f440b00180041000000800700003804000000000000")
        val modes = DisplayModesCodec.decode(golden)
        assertTrue(modes.remoteUnlock)
        assertTrue(modes.adjustable)
        assertEquals(1920, modes.currentWidth)
    }

    @Test
    fun setDisplayResolutionEncodesDimensionsAndRejectsReservedFields() {
        val event = RemoteInputEvent(
            type = InputType.SET_DISPLAY_RESOLUTION,
            value1 = 1920,
            value2 = 1080,
        )
        val golden = hex("494e50540b0018000e000000800700003804000000000000")
        assertArrayEquals(golden, InputEventCodec.encode(event))
        assertEquals(event, InputEventCodec.decode(golden))

        // Reserved flags, and a dimension below the smallest accepted one, are
        // both caught before the message can leave the client.
        assertProtocolFailure(golden.mutatedU16(10, 1)) { InputEventCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(12, 1)) { InputEventCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(16, 20_000)) { InputEventCodec.decode(it) }
    }

    @Test
    fun selectDisplayMatchesGoldenAndRejectsBadPayloads() {
        val golden = hex(
            "444953500b0010000f00000000000000" +
                "526f6f745c5061727365635c564441",
        )
        assertArrayEquals(golden, SelectDisplayCodec.encode("Root\\Parsec\\VDA"))

        // A payload that does not match the header, an empty id, and an id past
        // the host's limit are all caught before the message leaves the client.
        expectProtocolFailure { SelectDisplayCodec.encode("") }
        expectProtocolFailure {
            SelectDisplayCodec.encode("x".repeat(Protocol.MAX_DISPLAY_INSTANCE_ID_SIZE + 1))
        }
    }

    @Test
    fun displayTargetsDecodesVariableLengthEntriesAndRejectsTruncatedFrames() {
        // header (2 entries) + Parsec (2560x1440, current) + the NVIDIA panel.
        val golden = hex(
            "5343524e0b000c0002000000" +
                "0f0000001e000000000a0000a005000001000000" +
                "526f6f745c5061727365635c564441" +
                "506172736563205669727475616c20446973706c61792041646170746572" +
                "2c00000017000000700d0000a005000000000000" +
                "5043495c56454e5f31304445264445565f32363834265355425359535f3136374331304445265245565f4131" +
                "4e5649444941204765466f726365205254582034303930",
        )
        val decoded = DisplayTargetsCodec.decode(golden)
        assertEquals(2, decoded.targets.size)
        assertEquals(
            DisplayTarget(
                instanceId = "Root\\Parsec\\VDA",
                description = "Parsec Virtual Display Adapter",
                width = 2560,
                height = 1440,
                current = true,
            ),
            decoded.targets[0],
        )
        assertEquals(
            DisplayTarget(
                instanceId = "PCI\\VEN_10DE&DEV_2684&SUBSYS_167C10DE&REV_A1",
                description = "NVIDIA GeForce RTX 4090",
                width = 3440,
                height = 1440,
                current = false,
            ),
            decoded.targets[1],
        )

        assertProtocolFailure(golden.copyOf(11)) { DisplayTargetsCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(8, 3)) { DisplayTargetsCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(8, 99)) { DisplayTargetsCodec.decode(it) }
        // An entry whose declared instance id is zero-length.
        assertProtocolFailure(golden.mutatedInt(12, 0)) { DisplayTargetsCodec.decode(it) }
        // Declared string sizes running past the end of the frame.
        assertProtocolFailure(golden.mutatedInt(16, 4096)) { DisplayTargetsCodec.decode(it) }
        assertProtocolFailure(golden.copyOf(golden.size - 1)) { DisplayTargetsCodec.decode(it) }
    }

    /**
     * ★ Regression test for a real outage (2026-09-28), the sibling of the ClientConfig one.
     *
     * [InputEventCodec.validate] guards **both** directions, but that is easy to forget while reading
     * it: `REPORT_VIDEO_CODECS` looked like "a message the client only ever sends", so it was written
     * as an unconditional rejection — and the client then refused its own report and every session
     * died at `invalid input event fields or reserved flags`.
     *
     * Encoding the exact events the session sends is the point. Anything the client transmits has to
     * pass the client's own validation, or it never leaves the device.
     */
    @Test
    fun outboundMessagesSurviveTheClientsOwnValidation() {
        val allCodecs = RemoteInputEvent(
            type = InputType.REPORT_VIDEO_CODECS,
            flags = 0,
            value1 = Protocol.ALL_CODEC_BITS,
            value2 = 0,
        )
        assertEquals(allCodecs, InputEventCodec.decode(InputEventCodec.encode(allCodecs)))

        // A single-bit offer: the picker's "insist on this one" form, and the same message shape.
        val onlyH265 = RemoteInputEvent(
            type = InputType.REPORT_VIDEO_CODECS,
            flags = 0,
            value1 = Protocol.CODEC_BIT_H265,
            value2 = 0,
        )
        assertEquals(onlyH265, InputEventCodec.decode(InputEventCodec.encode(onlyH265)))

        // Reserved flags, a stray value2, and a bit no codec owns are still refused.
        val encoded = InputEventCodec.encode(allCodecs)
        assertProtocolFailure(encoded.mutatedU16(10, 1)) { InputEventCodec.decode(it) }
        assertProtocolFailure(encoded.mutatedInt(16, 1)) { InputEventCodec.decode(it) }
        assertProtocolFailure(encoded.mutatedInt(12, 1 shl 7)) { InputEventCodec.decode(it) }
    }

    private fun hex(value: String): ByteArray {
        require(value.length % 2 == 0)
        return ByteArray(value.length / 2) { index ->
            value.substring(index * 2, index * 2 + 2).toInt(16).toByte()
        }
    }

    private fun ByteArray.mutatedU16(offset: Int, value: Int): ByteArray = copyOf().apply {
        ByteBuffer.wrap(this).order(ByteOrder.LITTLE_ENDIAN).putShort(offset, value.toShort())
    }

    private fun ByteArray.mutatedInt(offset: Int, value: Int): ByteArray = copyOf().apply {
        ByteBuffer.wrap(this).order(ByteOrder.LITTLE_ENDIAN).putInt(offset, value)
    }

    private fun assertProtocolFailure(bytes: ByteArray, action: (ByteArray) -> Unit) {
        expectProtocolFailure { action(bytes) }
    }

    private fun expectProtocolFailure(action: () -> Unit) {
        try {
            action()
            fail("expected ProtocolException")
        } catch (_: ProtocolException) {
        }
    }

    @Test
    fun cursorStateDecodeReadsPositionAndFlags() {
        // magic CURS + version 11 + header size 24 + flags 7 (visible|embedded|inside)
        // + x 1920 + y 1080 + sequence 0.
        val golden = hex("435552530b00180007000000800700003804000000000000")
        assertEquals(
            CursorState(
                x = 1920,
                y = 1080,
                visible = true,
                embeddedInVideo = true,
                insideOutput = true,
            ),
            CursorStateCodec.decode(golden),
        )

        // ★ 这条守的是"解析必须先于能力位存在"：客户端声明 CLIENT_FLAG_CURSOR_STATE 之后主机
        //   才会发这条消息，而在解析加上之前，不认识的 magic 会走到 StreamHeader 兜底、
        //   被判成非法控制消息并**踢会话**。
        val invisibleOnly = hex("435552530b00180000000000800700003804000000000000")
        assertEquals(
            CursorState(1920, 1080, visible = false, embeddedInVideo = false, insideOutput = false),
            CursorStateCodec.decode(invisibleOnly),
        )

        // ★ 16 位的量程存在 32 位字段里 ⇒ 越界的值来自一个坏掉的对端。夹住而不是抛异常：
        //   位置差一点，比"光标不动了还不知道为什么"强。
        val outOfRange = hex("435552530b00180001000000ffff01000000000000000000")
        assertEquals(
            CursorState(65_535, 0, visible = true, embeddedInVideo = false, insideOutput = false),
            CursorStateCodec.decode(outOfRange),
        )

        assertProtocolFailure(golden.copyOf(23)) { CursorStateCodec.decode(it) }
        assertProtocolFailure(golden.mutatedInt(0, 0)) { CursorStateCodec.decode(it) }
    }
}
