package top.ozaoza.remoe.rtc

import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.ClientConfigCodec
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.ProtocolException
import top.ozaoza.remoe.protocol.VideoRateControl
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** Control-channel boundary. Signaling and media codecs continue to use their existing versions. */
internal class PairedWire private constructor(
    val version: Int,
    val flags: Int,
) {
    val usesDesktopGeometry: Boolean get() = flags and DESKTOP_GEOMETRY != 0
    // These are sent requests, not confirmation that host adaptation is active.
    val requestsWeakNetwork: Boolean get() = flags and WEAK_NETWORK != 0
    val requestsDynamicResolution: Boolean get() = flags and DYNAMIC_RESOLUTION != 0
    val requestsHdr10: Boolean get() = flags and HDR10 != 0
    val requestsHdrSwitch: Boolean get() = flags and HDR_SWITCH != 0

    enum class Answer(
        val version: Int, val offersAdaptation: Boolean = false, val offersHdr10: Boolean = false,
        val offersHdrSwitch: Boolean = false,
    ) {
        LEGACY(Protocol.VERSION),
        PAIRED(PAIRED_VERSION),
        PAIRED_WITH_ADAPTATION(PAIRED_VERSION, true),
        PAIRED_WITH_HDR10(PAIRED_VERSION, offersHdr10 = true),
        PAIRED_WITH_BOTH(PAIRED_VERSION, offersAdaptation = true, offersHdr10 = true),
        PAIRED_WITH_HDR_SWITCH(PAIRED_VERSION, true, true, true),
    }
    class Config internal constructor(val bytes: ByteArray, val session: PairedWire)

    /** [packet] is an ordinary, freshly produced v11 control packet, never RMCF. */
    fun encodeControl(packet: ByteArray): ByteArray {
        val header = checkedHeader(packet, Protocol.VERSION)
        when (header.getInt(0)) {
            Protocol.CLIENT_CONFIG_MAGIC -> throw ProtocolException("invalid outbound control path")
            AUTHOR_TEXT_MAGIC -> throw ProtocolException("TEXT was not negotiated")
            Protocol.UNLOCK_CREDENTIAL_MAGIC -> throw ProtocolException("remote unlock credentials are retired")
        }
        if (version == Protocol.VERSION) return packet
        return packet.copyOf().also { putVersion(it, version) }
    }

    /** Normalizes an owned receive buffer, after checking the version. */
    fun normalizeInboundControl(packet: ByteArray): Int {
        val magic = checkedHeader(packet, version).getInt(0)
        if (magic == Protocol.CLIENT_CONFIG_MAGIC || magic == AUTHOR_TEXT_MAGIC) {
            // These are not legacy host -> Android messages.
            throw ProtocolException("invalid inbound control path")
        }
        if (version != Protocol.VERSION) putVersion(packet, Protocol.VERSION)
        return magic
    }

    companion object {
        const val PAIRED_VERSION = 12
        const val DESKTOP_GEOMETRY = 0x100
        const val WEAK_NETWORK = 0x200
        const val DYNAMIC_RESOLUTION = 0x400
        const val HDR10 = 0x1000
        const val HDR_SWITCH = 0x2000
        const val LEGACY_FLAGS = 0x3f
        const val PAIRED_FLAGS = LEGACY_FLAGS or DESKTOP_GEOMETRY or
            WEAK_NETWORK or DYNAMIC_RESOLUTION or HDR10 or HDR_SWITCH
        private const val AUTHOR_TEXT_MAGIC = 0x54584554

        private const val VERSION_OFFSET = 4
        private const val FLAGS_OFFSET = 24
        private const val PAIRED_ATTRIBUTE = "a=x-remoe-paired"
        private const val ADAPTATION_ATTRIBUTE = "a=x-remoe-adaptation"
        private const val HDR_ATTRIBUTE = "a=x-remoe-hdr10"
        private const val SWITCH_ATTRIBUTE = "a=x-remoe-hdr-switch"

        fun parseAnswer(sdp: String): Answer {
            var paired: String? = null
            var adaptation: String? = null
            var pairedCount = 0
            var adaptationCount = 0
            var hdrCount = 0
            var hdr = false
            var switchCount = 0
            var hdrSwitch = false
            for (rawLine in sdp.splitToSequence('\n')) {
                val line = rawLine.removeSuffix("\r")
                if (line.startsWith("m=")) {
                    val v12 = pairedCount == 1 && paired == "$PAIRED_ATTRIBUTE:$PAIRED_VERSION"
                    if (!v12) return Answer.LEGACY
                    val offersAdaptation = adaptationCount == 1 && adaptation == "$ADAPTATION_ATTRIBUTE:1"
                    return when {
                        hdrCount == 1 && hdr && offersAdaptation && switchCount == 1 && hdrSwitch ->
                            Answer.PAIRED_WITH_HDR_SWITCH
                        hdrCount == 1 && hdr && offersAdaptation -> Answer.PAIRED_WITH_BOTH
                        hdrCount == 1 && hdr -> Answer.PAIRED_WITH_HDR10
                        offersAdaptation -> Answer.PAIRED_WITH_ADAPTATION
                        else -> Answer.PAIRED
                    }
                }
                if (mentionsAttribute(line, SWITCH_ATTRIBUTE)) {
                    ++switchCount
                    hdrSwitch = line == "$SWITCH_ATTRIBUTE:1"
                }
                if (mentionsAttribute(line, HDR_ATTRIBUTE)) {
                    ++hdrCount
                    hdr = line == "$HDR_ATTRIBUTE:1"
                }
                if (mentionsAttribute(line, PAIRED_ATTRIBUTE)) {
                    paired = line
                    ++pairedCount
                }
                if (mentionsAttribute(line, ADAPTATION_ATTRIBUTE)) {
                    adaptation = line
                    ++adaptationCount
                }
            }
            return Answer.LEGACY
        }

        /** Encode with the unchanged legacy codec, then patch only the boundary fields. */
        fun prepareConfig(
            config: ClientConfig,
            answer: Answer,
            weakNetwork: Boolean = false,
            dynamicResolution: Boolean = false,
            preferHdr10: Boolean = false,
        ): Config {
            // Callers cannot inject extension (or unknown) bits into the legacy configuration.
            if (config.flags and LEGACY_FLAGS.inv() != 0) throw ProtocolException("unknown legacy Config flags")
            val bytes = ClientConfigCodec.encode(config)
            var flags = config.flags
            if (answer.version == PAIRED_VERSION) {
                flags = flags or DESKTOP_GEOMETRY
                // Never combine this upgrade with the legacy VCHK-only video mode.
                if (answer.offersHdr10 && preferHdr10 && flags and 0x04 == 0) flags = flags or HDR10
                if (answer.offersHdrSwitch && flags and HDR10 != 0) flags = flags or HDR_SWITCH
                if (answer.offersAdaptation && config.rateControl == VideoRateControl.CBR) {
                    if (weakNetwork) flags = flags or WEAK_NETWORK
                    if (dynamicResolution && flags and DESKTOP_GEOMETRY != 0) flags = flags or DYNAMIC_RESOLUTION
                }
                putVersion(bytes, PAIRED_VERSION)
                bytes.leView().putInt(FLAGS_OFFSET, flags)
            }
            return Config(bytes, PairedWire(answer.version, flags))
        }

        // The author's v11 Host may see our codec-selection bit as its file-clipboard bit.
        // Drop that unsupported frame before checking the negotiated control version.
        fun isUnsupportedFileFrame(packet: ByteArray): Boolean = packet.size >= Int.SIZE_BYTES &&
            packet[0] == 0x46.toByte() && packet[1] == 0x43.toByte() &&
            packet[2] == 0x4c.toByte() && packet[3] == 0x50.toByte() // FCLP

        private fun mentionsAttribute(line: String, attribute: String): Boolean {
            val candidate = line.trimStart()
            return candidate.startsWith(attribute, ignoreCase = true) &&
                candidate.getOrNull(attribute.length).let { it == null || it == ':' || it.isWhitespace() }
        }

        private fun checkedHeader(packet: ByteArray, expectedVersion: Int): ByteBuffer {
            if (packet.size < VERSION_OFFSET + Short.SIZE_BYTES) throw ProtocolException("short control header")
            val header = packet.leView()
            val actual = header.getShort(VERSION_OFFSET).toInt() and 0xffff
            if (actual != expectedVersion) {
                throw ProtocolException("control version $actual does not match $expectedVersion")
            }
            return header
        }

        private fun putVersion(packet: ByteArray, version: Int) {
            packet.leView().putShort(VERSION_OFFSET, version.toShort())
        }

        private fun ByteArray.leView(): ByteBuffer = ByteBuffer.wrap(this).order(ByteOrder.LITTLE_ENDIAN)
    }
}
