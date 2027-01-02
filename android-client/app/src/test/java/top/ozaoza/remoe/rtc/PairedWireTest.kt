package top.ozaoza.remoe.rtc

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.ClientConfigCodec
import top.ozaoza.remoe.protocol.InputEventCodec
import top.ozaoza.remoe.protocol.InputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.ProtocolException
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.protocol.RemoteUnlockDetail
import top.ozaoza.remoe.protocol.RemoteUnlockState
import top.ozaoza.remoe.protocol.RemoteUnlockStateCodec
import top.ozaoza.remoe.protocol.StreamHeaderCodec
import top.ozaoza.remoe.protocol.StreamReadyCodec
import top.ozaoza.remoe.protocol.TextInputCodec
import top.ozaoza.remoe.protocol.VideoRateControl
import java.nio.ByteBuffer
import java.nio.ByteOrder

class PairedWireTest {
    private val marker = "a=x-remoe-paired:12"
    private val fileMarker = "a=x-remoe-file:FCLP"
    private val adaptationMarker = "a=x-remoe-adaptation:1"
    private val config = ClientConfig(flags = 0x3b)

    @Test fun onlyAnExactUniqueSessionAttributeSelectsV12() {
        assertEquals(PairedWire.Answer.PAIRED, PairedWire.parseAnswer(sdp(marker)))
        assertEquals(PairedWire.Answer.PAIRED, PairedWire.parseAnswer(sdp(marker).replace("\r\n", "\n")))
        listOf(
            sdp(), sdp("a=x-remoe-paired:11"), sdp("a=x-remoe-paired:120"),
            sdp(" $marker"), sdp("$marker "), sdp(marker.uppercase()), sdp(marker, marker),
            sdp(marker, "a=x-remoe-paired :12"), sdp(marker, "a=x-remoe-paired:11"),
            sdp() + "$marker\r\n", "v=0\r\n$marker\r\n",
        ).forEach { assertEquals(it, PairedWire.Answer.LEGACY, PairedWire.parseAnswer(it)) }
    }

    @Test fun fileAdvertisementsNeverChangeAndroidConfig() {
        val paired = PairedWire.parseAnswer(sdp(marker))
        val adaptive = PairedWire.parseAnswer(sdp(marker, adaptationMarker))
        for (attribute in listOf(fileMarker, "a=x-remoe-file:1")) {
            assertEquals(PairedWire.Answer.LEGACY, PairedWire.parseAnswer(sdp(attribute)))
            assertEquals(paired, PairedWire.parseAnswer(sdp(marker, attribute)))
            val expected = PairedWire.prepareConfig(config, adaptive, weakNetwork = true, dynamicResolution = true)
            val answer = PairedWire.parseAnswer(sdp(marker, attribute, adaptationMarker))
            val actual = PairedWire.prepareConfig(config, answer, weakNetwork = true, dynamicResolution = true)
            assertArrayEquals(expected.bytes, actual.bytes)
            assertEquals(12, actual.session.version)
            assertEquals(0, actual.session.flags and 0x80)
            assertEquals(0, actual.session.flags and 0x40)
            assertTrue(actual.session.usesDesktopGeometry)
            assertTrue(actual.session.requestsWeakNetwork)
            assertTrue(actual.session.requestsDynamicResolution)
        }
    }

    @Test fun configChangesOnlyVersionAndFourByteFlagField() {
        val legacy = PairedWire.prepareConfig(config, PairedWire.Answer.LEGACY)
        assertArrayEquals(ClientConfigCodec.encode(config), legacy.bytes)
        assertEquals(36, legacy.bytes.size)
        assertFalse(legacy.session.usesDesktopGeometry)
        assertEquals(0, legacy.session.flags and 0x40)
        val paired = PairedWire.prepareConfig(config, PairedWire.Answer.PAIRED)
        val expected = legacy.bytes.copyOf().apply {
            this[4] = 12
            this[24] = 0x3b
            this[25] = 1
        }
        assertArrayEquals(expected, paired.bytes)
        assertEquals(0x13b, paired.session.flags)
        assertEquals(0, paired.session.flags and 0x40)
        assertTrue(paired.session.usesDesktopGeometry)
        assertFalse(paired.session.requestsWeakNetwork)
        assertFalse(paired.session.requestsDynamicResolution)
        for (answer in PairedWire.Answer.entries) {
            for (flag in listOf(0x40, 0x80, 0x100, 0x200, 0x400, 0x800, Int.MIN_VALUE)) {
                rejects { PairedWire.prepareConfig(config.copy(flags = flag), answer) }
            }
        }
    }

    @Test fun adaptationNeedsExactUniqueSessionAdvertisementAndRealPairedV12() {
        assertEquals(PairedWire.Answer.PAIRED_WITH_ADAPTATION, PairedWire.parseAnswer(sdp(adaptationMarker, marker)))
        assertEquals(PairedWire.Answer.PAIRED_WITH_ADAPTATION,
            PairedWire.parseAnswer(sdp(marker, fileMarker, adaptationMarker)))
        listOf(
            sdp(adaptationMarker), sdp("a=x-remoe-paired:11", adaptationMarker),
            sdp(marker, marker, adaptationMarker), sdp(marker, "a=x-remoe-paired :12", adaptationMarker),
            sdp(adaptationMarker) + "$marker\r\n", "v=0\r\n$marker\r\n$adaptationMarker\r\n",
        ).forEach { assertEquals(it, PairedWire.Answer.LEGACY, PairedWire.parseAnswer(it)) }
        listOf(
            sdp(marker, fileMarker), sdp(marker, fileMarker) + "$adaptationMarker\r\n",
            sdp(marker, fileMarker, "a=x-remoe-adaptation"), sdp(marker, fileMarker, "a=x-remoe-adaptation:0"),
            sdp(marker, fileMarker, "a=x-remoe-adaptation:01"), sdp(marker, fileMarker, "$adaptationMarker "),
            sdp(marker, fileMarker, " $adaptationMarker"), sdp(marker, fileMarker, adaptationMarker.uppercase()),
            sdp(marker, fileMarker, adaptationMarker, adaptationMarker),
            sdp(marker, fileMarker, adaptationMarker, " a=x-remoe-adaptation :0"),
            sdp(marker, fileMarker, adaptationMarker, adaptationMarker.uppercase()),
        ).forEach {
            val answer = PairedWire.parseAnswer(it)
            assertEquals(it, PairedWire.Answer.PAIRED, answer)
            assertFalse(answer.offersAdaptation)
            assertEquals(0x13b, PairedWire.prepareConfig(config, answer, weakNetwork = true, dynamicResolution = true).session.flags)
        }
    }

    @Test fun adaptationFlagsAreOffByDefaultAndIndependentInCbrConfig() {
        assertEquals(0x373f, PairedWire.PAIRED_FLAGS)
        val switching = PairedWire.parseAnswer(sdp(marker, adaptationMarker, "a=x-remoe-hdr10:1", "a=x-remoe-hdr-switch:1"))
        assertEquals(0x13b, PairedWire.prepareConfig(config, switching).session.flags)
        assertEquals(0x313b, PairedWire.prepareConfig(config, switching, preferHdr10 = true).session.flags)
        assertEquals(0x73f, PairedWire.PAIRED_FLAGS and (PairedWire.HDR10 or PairedWire.HDR_SWITCH).inv())
        val hdr = PairedWire.parseAnswer(sdp(marker, adaptationMarker, "a=x-remoe-hdr10:1"))
        assertEquals(0x13b, PairedWire.prepareConfig(config, hdr).session.flags)
        assertEquals(0x113b, PairedWire.prepareConfig(config, hdr, preferHdr10 = true).session.flags)
        val answer = PairedWire.parseAnswer(sdp(marker, fileMarker, adaptationMarker))
        assertTrue(answer.offersAdaptation)
        val default = PairedWire.prepareConfig(config, answer)
        assertEquals(0x13b, default.session.flags)
        assertFalse(default.session.requestsWeakNetwork)
        assertFalse(default.session.requestsDynamicResolution)
        for ((weak, dynamic, expectedFlags) in listOf(
            Triple(false, false, 0x13b), Triple(true, false, 0x33b),
            Triple(false, true, 0x53b), Triple(true, true, 0x73b),
        )) {
            val prepared = PairedWire.prepareConfig(
                config, answer, weakNetwork = weak, dynamicResolution = dynamic,
            )
            val expected = default.bytes.copyOf()
            ByteBuffer.wrap(expected).order(ByteOrder.LITTLE_ENDIAN).putInt(24, expectedFlags)
            assertArrayEquals(expected, prepared.bytes)
            assertEquals(expectedFlags, prepared.session.flags)
            assertEquals(weak, prepared.session.requestsWeakNetwork)
            assertEquals(dynamic, prepared.session.requestsDynamicResolution)
            assertTrue(prepared.session.usesDesktopGeometry)
            assertEquals(0, prepared.session.flags and 0x40)
        }
    }

    @Test fun adaptationRequestsDowngradeOnOldAnswersAndFixedQuality() {
        for ((legacySdp, expectedFlags) in listOf(sdp() to 0x3b, sdp(marker) to 0x13b, sdp(marker, fileMarker) to 0x13b)) {
            val answer = PairedWire.parseAnswer(legacySdp)
            val plain = PairedWire.prepareConfig(config, answer)
            val requested = PairedWire.prepareConfig(config, answer, weakNetwork = true, dynamicResolution = true)
            assertArrayEquals(plain.bytes, requested.bytes)
            assertEquals(expectedFlags, requested.session.flags)
            assertFalse(requested.session.requestsWeakNetwork)
            assertFalse(requested.session.requestsDynamicResolution)
        }
        val quality = config.copy(rateControl = VideoRateControl.FIXED_QUALITY, quality = 25)
        val answer = PairedWire.parseAnswer(sdp(marker, adaptationMarker, fileMarker))
        assertTrue(answer.offersAdaptation)
        val plain = PairedWire.prepareConfig(quality, answer)
        val requested = PairedWire.prepareConfig(quality, answer, weakNetwork = true, dynamicResolution = true)
        assertArrayEquals(plain.bytes, requested.bytes)
        assertEquals(0x13b, requested.session.flags)
        assertFalse(requested.session.requestsWeakNetwork)
        assertFalse(requested.session.requestsDynamicResolution)
    }

    @Test fun existingPacketsKeepTheirPayloadAndRejectCrossingTheSessionVersion() {
        val legacy = PairedWire.prepareConfig(config, PairedWire.Answer.LEGACY).session
        val paired = PairedWire.prepareConfig(config, PairedWire.Answer.PAIRED).session
        val input = InputEventCodec.encode(RemoteInputEvent(type = InputType.REPORT_VIDEO_CODECS, value1 = 1))
        val replacement = TextInputCodec.encode(1, "测", 7u)
        val streamReady = StreamReadyCodec.encode()
        listOf(input, replacement, streamReady).forEach { packet ->
            assertArrayEquals(packet, legacy.encodeControl(packet))
            val expected = packet.copyOf().apply { this[4] = 12 }
            assertArrayEquals(expected, paired.encodeControl(packet))
            rejects { paired.encodeControl(expected) }
        }

        // Host RMOE bit8: coded size is absent here; true ultrawide desktop width is retained.
        val stream = ByteBuffer.allocate(44).order(ByteOrder.LITTLE_ENDIAN).apply {
            putInt(Protocol.STREAM_MAGIC); putShort(12); putShort(44)
            putInt(Protocol.CODEC_H264); putInt(5120); putInt(1440)
            putInt(60); putInt(1); putInt(10_000_000)
            putInt(0); putInt(0); putInt(0)
        }.array()
        rejects { legacy.normalizeInboundControl(stream) }
        rejects { paired.normalizeInboundControl(stream.copyOf().apply { this[4] = 11 }) }
        rejects { paired.normalizeInboundControl(stream.copyOf().apply { this[5] = 1 }) }
        rejects { paired.normalizeInboundControl(ByteArray(5)) }
        assertEquals(Protocol.STREAM_MAGIC, paired.normalizeInboundControl(stream))
        assertEquals(5120, StreamHeaderCodec.decode(stream).width)
        assertEquals(1440, StreamHeaderCodec.decode(stream).height)
    }

    @Test fun retiredUnlockCredentialsAreNeverSentButOldProgressStillDecodes() {
        val credentialFrame = ByteBuffer.allocate(23).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(0x434c4e55).putShort(11).putShort(20).putInt(3).putInt(7).putInt(0)
            .put(0x41).put(0).put(0x42).array()
        for (answer in PairedWire.Answer.entries) {
            val wire = PairedWire.prepareConfig(config, answer).session
            rejects { wire.encodeControl(credentialFrame) }

            val progress = ByteBuffer.allocate(20).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(0x53524c55).putShort(wire.version.toShort()).putShort(20)
                .putShort(6).putShort(9).putLong(0).array()
            assertEquals(RemoteUnlockStateCodec.MAGIC, wire.normalizeInboundControl(progress))
            val report = RemoteUnlockStateCodec.decode(progress)
            assertEquals(RemoteUnlockState.FAILED, report.state)
            assertEquals(RemoteUnlockDetail.NOT_LOCKED, report.detail)
        }
    }

    @Test fun originalEditsStayIntactAndCommitFramesAreNeverNegotiated() {
        for (answer in PairedWire.Answer.entries) {
            val wire = PairedWire.prepareConfig(config, answer).session
            assertEquals(0, wire.flags and 0x40)
            for ((deletes, value) in listOf(0 to "ni", 2 to "你", 1 to "")) {
                val edit = TextInputCodec.encode(deletes, value, 7u)
                val expected = edit.copyOf().apply { this[4] = wire.version.toByte() }
                assertArrayEquals(expected, wire.encodeControl(edit))
            }
            val text = ByteBuffer.allocate(17).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(0x54584554).putShort(11).putShort(16).putInt(1).putInt(7).put(65).array()
            rejects { wire.encodeControl(text) }
            text[4] = wire.version.toByte()
            rejects { wire.normalizeInboundControl(text) }
        }
    }

    @Test fun oldHostFileMagicIsRecognizedBeforeControlVersionValidation() {
        val file = ByteBuffer.allocate(36).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(0x504c4346).putShort(1).putShort(36).array()
        assertTrue(PairedWire.isUnsupportedFileFrame(file))
        assertFalse(PairedWire.isUnsupportedFileFrame(file.copyOf(3)))
        assertFalse(PairedWire.isUnsupportedFileFrame(StreamReadyCodec.encode()))
    }

    private fun sdp(vararg attrs: String): String =
        (listOf("v=0") + attrs + "m=application 9 UDP/DTLS/SCTP webrtc-datachannel").joinToString("\r\n", postfix = "\r\n")

    private fun rejects(block: () -> Any?) {
        try {
            block()
            fail("Expected a ProtocolException")
        } catch (_: ProtocolException) {
            // Expected.
        }
    }
}
