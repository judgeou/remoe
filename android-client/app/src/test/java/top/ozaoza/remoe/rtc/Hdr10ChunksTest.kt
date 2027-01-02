package top.ozaoza.remoe.rtc

import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class Hdr10ChunksTest {
    @Test fun newDisplayRequiresOwnKeyframeEvenWithOldVideoInFlight() {
        val chunks = Hdr10Chunks(1, round = 3)
        assertNull(chunks.push(message(number = 1L shl 32, flags = 7)))
        assertNull(chunks.push(message(number = 0L)))
        assertTrue(checkNotNull(chunks.push(message(number = 3L shl 32))).keyFrame)
        assertNull(chunks.push(message(number = (1L shl 32) + 1)))
        assertFalse(checkNotNull(chunks.push(message(number = (3L shl 32) + 1, flags = HDR))).keyFrame)
        rejects { Hdr10Chunks(1, 4).push(message(number = 4L shl 32, flags = HDR)) }
    }

    @Test fun decodesNativeV11HeaderAndHevcFlag() {
        val message = byteArrayOf(
            0x56, 0x43, 0x48, 0x4b, 0x0b, 0, 0x24, 0, // magic, version, header size
            7, 0, 0, 0, // key | HDR | HEVC
            0, 0, 0, 0, 0, 0, 0, 0, // frame zero
            8, 7, 6, 5, 4, 3, 2, 1, // timestamp, LE
            3, 0, 0, 0, 0, 0, 0, 0, // size, offset
            10, 20, 30, // payload
        )
        val result = checkNotNull(Hdr10Chunks(2).push(message))
        assertEquals(0x0102030405060708L, result.timestampUs)
        assertTrue(result.keyFrame)
        assertArrayEquals(byteArrayOf(10, 20, 30), result.data)
        rejects { Hdr10Chunks(1).push(message) }
    }

    @Test fun reassemblesOutOfOrderAndDrainsCompleteFramesInSequence() {
        val chunks = Hdr10Chunks(1) { 0L }
        val payload = ByteArray(CHUNK + 7) { (it * 17 + it / CHUNK).toByte() }
        val tail = message(size = payload.size, offset = CHUNK, payload = payload.copyOfRange(CHUNK, payload.size))
        val head = message(size = payload.size, payload = payload.copyOfRange(0, CHUNK))
        assertNull(chunks.push(tail))
        assertNull(chunks.push(tail.copyOf()))
        assertNull(chunks.push(message(number = 2, timestampUs = 42, flags = HDR)))
        assertNull(chunks.push(message(number = 1, timestampUs = 41, flags = HDR)))
        assertNull(chunks.poll())
        val key = checkNotNull(chunks.push(head))
        assertArrayEquals(payload, key.data)
        assertTrue(key.keyFrame)
        assertEquals(40L, key.timestampUs)
        val next = checkNotNull(chunks.poll())
        assertFalse(next.keyFrame)
        assertEquals(41L, next.timestampUs)
        assertEquals(42L, checkNotNull(chunks.poll()).timestampUs)
        assertNull(chunks.poll())
        assertNull(chunks.push(head)) // An already delivered frame remains stale.
        assertNull(chunks.push(tail))
    }

    @Test fun holdsLaterFramesAcrossAGapAndRejectsBeyondWindow() {
        val chunks = Hdr10Chunks(1) { 0L }
        assertTrue(checkNotNull(chunks.push(message())).keyFrame)
        assertNull(chunks.push(message(number = 2, flags = HDR)))
        assertNull(chunks.push(message(number = 4))) // A later key does not cover a missing frame here.
        assertNull(chunks.push(message(number = 9, flags = HDR))) // Eight ahead of frame 1.
        assertNull(chunks.poll())
        rejects { chunks.push(message(number = 10, flags = HDR)) }
    }

    @Test fun initialFrameMustBeKeyEvenIfLaterKeyAlreadyArrived() {
        val chunks = Hdr10Chunks(1) { 0L }
        assertNull(chunks.push(message(number = 1)))
        rejects { chunks.push(message(flags = HDR)) }
    }

    @Test fun watchdogExpiresAnObservedGapButNotAnIdleStream() {
        var now = 0L
        val chunks = Hdr10Chunks(1) { now }
        checkNotNull(chunks.push(message()))
        now += 60_000_000_000L
        chunks.checkTimeout()
        assertNull(chunks.push(message(number = 2, flags = HDR))) // No chunks for frame 1.
        now += 499_000_000
        chunks.checkTimeout()
        assertNull(chunks.push(message(number = 2, flags = HDR))) // Duplicates do not extend the deadline.
        now += 1_000_000
        rejects { chunks.checkTimeout() }
        rejects { chunks.push(message(number = 1, flags = HDR)) }
    }

    @Test fun progressingPastOneGapGivesTheNextGapItsOwnDeadline() {
        var now = 0L
        val chunks = Hdr10Chunks(1) { now }
        assertNull(chunks.push(message(size = CHUNK + 1))) // Frame 0 missing the last byte.
        assertNull(chunks.push(message(number = 2, flags = HDR)))
        now = 400_000_000
        checkNotNull(chunks.push(message(size = CHUNK + 1, offset = CHUNK)))
        now = 800_000_000
        chunks.checkTimeout()
        assertFalse(checkNotNull(chunks.push(message(number = 1, flags = HDR))).keyFrame)
        assertFalse(checkNotNull(chunks.poll()).keyFrame)
        now = 2_000_000_000L
        chunks.checkTimeout()
    }

    @Test fun watchdogAlsoExpiresASinglePartialFrameWithNoMoreTraffic() {
        var now = 0L
        val chunks = Hdr10Chunks(1) { now }
        assertNull(chunks.push(message(size = CHUNK + 1, offset = CHUNK)))
        now = 500_000_000
        rejects { chunks.checkTimeout() }
    }

    @Test fun rejectsUnnegotiatedCodecAndInvalidHeadersBeforeAllocation() {
        for (codec in listOf(0, 3, -1)) rejects { Hdr10Chunks(codec) }
        val malformed = listOf(
            message().copyOf(36),
            message().copyOf(35),
            message(magic = 0),
            message(version = 12),
            message(headerSize = 40),
            message(flags = KEY),
            message(flags = HDR or KEY or 8),
            message(flags = HDR or KEY or Int.MIN_VALUE),
            message(number = -1),
            message(timestampUs = -1),
            message(size = 0, payload = byteArrayOf(0)),
            message(size = -1, payload = byteArrayOf(0)),
            message(size = MAX_FRAME + 1),
            message(offset = -1, payload = byteArrayOf(0)),
            message(offset = 1, size = CHUNK + 1),
            message(offset = CHUNK, size = CHUNK, payload = byteArrayOf(0)),
            message(size = CHUNK + 7, payload = ByteArray(CHUNK - 1)),
            message(size = CHUNK + 7, offset = CHUNK, payload = ByteArray(6)),
            message(size = CHUNK + 7, offset = CHUNK, payload = ByteArray(8)),
            message(size = CHUNK + 1, payload = ByteArray(CHUNK + 1)),
        )
        for (bytes in malformed) rejects { Hdr10Chunks(1).push(bytes) }
        rejects { Hdr10Chunks(2).push(message()) }
    }

    @Test fun rejectsInconsistentMetadataAndConflictingDuplicates() {
        for (bad in listOf(
            message(number = 1, size = CHUNK + 1, offset = CHUNK, timestampUs = 41),
            message(number = 1, size = CHUNK + 2, offset = CHUNK),
            message(number = 1, size = CHUNK + 1, offset = CHUNK, flags = HDR),
            message(number = 1, size = CHUNK + 1, payload = ByteArray(CHUNK) { 24 }),
        )) {
            val chunks = Hdr10Chunks(1) { 0L }
            checkNotNull(chunks.push(message()))
            assertNull(chunks.push(message(number = 1, size = CHUNK + 1)))
            rejects { chunks.push(bad) }
        }
    }

    @Test fun acceptsExactlyEightMibAcross512FullChunks() {
        val chunks = Hdr10Chunks(1) { 0L }
        val expected = ByteArray(MAX_FRAME) { (it / CHUNK + it).toByte() }
        for (offset in (MAX_FRAME - CHUNK) downTo CHUNK step CHUNK) {
            val payload = expected.copyOfRange(offset, offset + CHUNK)
            assertNull(chunks.push(message(size = MAX_FRAME, offset = offset, payload = payload)))
        }
        val head = message(size = MAX_FRAME, payload = expected.copyOfRange(0, CHUNK))
        val result = checkNotNull(chunks.push(head))
        assertArrayEquals(expected, result.data)
    }

    @Test fun rejectsOversubscribingTheSharedFrameBuffer() {
        val chunks = Hdr10Chunks(1) { 0L }
        assertNull(chunks.push(message(size = MAX_FRAME)))
        assertNull(chunks.push(message(number = 1, size = MAX_FRAME, flags = HDR)))
        rejects { chunks.push(message(number = 2, flags = HDR)) }
    }

    private fun rejects(operation: () -> Unit) {
        assertThrows(IllegalArgumentException::class.java) { operation() }
    }

    private fun message(
        number: Long = 0,
        flags: Int = KEY or HDR,
        size: Int = 1,
        offset: Int = 0,
        timestampUs: Long = 40,
        magic: Int = 0x4B484356,
        version: Short = 11,
        headerSize: Short = 36,
        payload: ByteArray = ByteArray(minOf(CHUNK, size - offset)),
    ): ByteArray = ByteBuffer.allocate(36 + payload.size).order(ByteOrder.LITTLE_ENDIAN)
        .putInt(magic).putShort(version).putShort(headerSize).putInt(flags)
        .putLong(number).putLong(timestampUs).putInt(size).putInt(offset).put(payload).array()

    private companion object {
        const val CHUNK = 16 * 1024
        const val MAX_FRAME = 8 * 1024 * 1024
        const val KEY = 1
        const val HDR = 2
    }
}
