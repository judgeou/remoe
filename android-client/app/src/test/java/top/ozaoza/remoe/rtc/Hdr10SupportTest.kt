package top.ozaoza.remoe.rtc

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class Hdr10SupportTest {
    @Test fun hevcCollectsVpsSpsPpsWithFourByteStartCodes() {
        val vps = nal(type = 32, shortStart = true)
        val sps = nal(type = 33)
        val pps = nal(type = 34, shortStart = true)
        val sei = nal(type = 39)
        val idr = nal(type = 20)
        val frame = vps + bytes(0, 0) + sps + pps + sei + idr
        assertArrayEquals(
            nal(type = 32) + nal(type = 33) + nal(type = 34),
            Hdr10StreamHeaders.validateFirstAccessUnit(Hdr10Support.HEVC, frame),
        )
    }

    @Test fun hevcRejectsMissingOrLateParameterSetsAndNonIrap() {
        val vps = nal(type = 32)
        val sps = nal(type = 33)
        val pps = nal(type = 34)
        val idr = nal(type = 19)
        listOf(
            vps + pps + idr,
            vps + sps + idr + pps,
            vps + sps + pps + nal(type = 1),
            vps + sps + pps,
            vps + sps + pps + bytes(0, 0, 1, 38, 0, 0x80), // forbidden temporal_id_plus1 = 0
            vps + sps + pps + bytes(0, 0, 1, 38),
        ).forEach { frame ->
            assertThrows(IllegalArgumentException::class.java) {
                Hdr10StreamHeaders.validateFirstAccessUnit(Hdr10Support.HEVC, frame)
            }
        }
    }

    @Test fun av1ValidatesLowOverheadObusAndLeavesSequenceHeaderInBand() {
        val delimiter = bytes(0x12, 0)
        val seq = bytes(0x0a, 1, 0x40)
        // OBU_FRAME, extension header and a two-byte LEB128 size (128 bytes).
        val frame = bytes(0x36, 0, 0x80, 1) + ByteArray(128)
        assertNull(Hdr10StreamHeaders.validateFirstAccessUnit(Hdr10Support.AV1, delimiter + seq + frame))
        val frameHeaderAndTileGroup = bytes(0x1a, 1, 0x40, 0x22, 1, 0x40)
        assertNull(Hdr10StreamHeaders.validateFirstAccessUnit(Hdr10Support.AV1, seq + frameHeaderAndTileGroup))
    }

    @Test fun av1RejectsMissingSequenceAndMalformedObuHeadersOrSizes() {
        val seq = bytes(0x0a, 1, 0x40)
        val frame = bytes(0x32, 1, 0x40)
        listOf(
            frame, seq, frame + seq, seq + seq + frame,
            bytes(0x08, 0x40) + frame, // OBU has no size field
            bytes(0x8a, 1, 0x40) + frame, // forbidden bit
            seq + bytes(0x36, 1, 1, 0x40), // reserved extension bits
            seq + bytes(0x32, 2, 0x40), // truncated payload
            seq + bytes(0x1a, 1, 0x40), // frame header with no tile group
            seq + bytes(0x22, 1, 0x40), // tile group with no frame header
            seq + bytes(0x32) + ByteArray(8) { 0x80.toByte() }, // unterminated LEB128
        ).forEach { input ->
            assertThrows(IllegalArgumentException::class.java) {
                Hdr10StreamHeaders.validateFirstAccessUnit(Hdr10Support.AV1, input)
            }
        }
    }

    private fun nal(type: Int, shortStart: Boolean = false): ByteArray =
        (if (shortStart) bytes(0, 0, 1) else bytes(0, 0, 0, 1)) + bytes(type shl 1, 1, 0x80)

    private fun bytes(vararg values: Int): ByteArray = ByteArray(values.size) { values[it].toByte() }
}
