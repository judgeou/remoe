package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.Protocol

class Hdr10OfferTest {
    private val marker = "a=x-remoe-hdr10:1"
    private fun config(opt: Boolean, offer: String, paired: Boolean = true): PairedWire.Config {
        val ver = if (paired) "a=x-remoe-paired:12\r\n" else ""
        val answer = PairedWire.parseAnswer("v=0\r\n${ver}a=x-remoe-adaptation:1\r\n$offer\r\nm=video 0\r\n")
        return PairedWire.prepareConfig(ClientConfig(flags = 0x3b), answer, preferHdr10 = opt)
    }

    @Test fun switchRequiresBothMarkersAndOriginalHdrOptIn() {
        val extra = "a=x-remoe-hdr-switch:1"
        val combined = "$marker\n$extra"
        assertTrue(config(true, combined).session.requestsHdrSwitch)
        for (bad in listOf(marker, extra, "$combined\n$extra", "$combined ", "$combined\n$marker")) {
            assertFalse(config(true, bad).session.requestsHdrSwitch)
        }
        assertFalse(config(false, combined).session.requestsHdrSwitch)
        assertFalse(config(true, combined, false).session.requestsHdrSwitch)
    }

    @Test fun aDisplaySwitchDoesNotNeedDecoderRetryBudget() {
        val rounds = Hdr10Rounds()
        assertTrue(rounds.retryVideo(0))
        assertTrue(rounds.retryVideo(1500))
        assertFalse(rounds.retryVideo(3000))
        assertTrue(rounds.accept(Hdr10Offer(1, 3440, 1440, 4)))
        assertTrue(rounds.retryVideo(33000))
    }

    @Test fun samePeerCanReturnToHdrAndIgnoresDelayedSignals() {
        val rounds = Hdr10Rounds()
        val start = Hdr10Offer(1, 3440, 1440, 1)
        val stop = Hdr10Offer.STOP.copy(round = 1)
        assertTrue(rounds.accept(start))
        assertTrue(rounds.accept(stop))
        assertFalse(rounds.accept(start))
        assertTrue(rounds.accept(stop.copy(round = 2))) // SDR-only monitor
        val back = start.copy(round = 3)
        assertTrue(rounds.accept(back))
        assertFalse(rounds.accept(stop))
        assertFalse(rounds.accept(back))
        assertTrue(rounds.accept(back.copy(round = 5))) // rapid switch
        assertTrue(Hdr10Rounds().run { accept(stop) && accept(back) })
        assertEquals(0x38000, java.nio.ByteBuffer.wrap(back.pauseForRecovery())
            .order(java.nio.ByteOrder.LITTLE_ENDIAN).getInt(8))
        assertArrayEquals(Hdr10Offer.STOP.reply(0), start.copy(round = 0).pauseForRecovery())
        assertEquals(back, Hdr10Offer.decode(back.reply(1), tagged = true))
        assertEquals(stop.copy(round = 3), Hdr10Offer.decode(back.reply(0), tagged = true))
        assertThrows(IllegalArgumentException::class.java) { Hdr10Offer.decode(back.reply(1)) }
        assertThrows(IllegalArgumentException::class.java) { Hdr10Offer.decode(Hdr10Offer.STOP.reply(0), true) }
    }

    @Test fun requiresUserAndUniqueSessionMarker() {
        assertArrayEquals(config(false, "").bytes, config(false, marker).bytes)
        assertTrue(config(true, marker).session.requestsHdr10)
        assertFalse(config(true, marker, false).session.requestsHdr10)
        listOf("", "$marker ", " $marker", "${marker}0", "$marker\n$marker", "m=audio 0\n$marker").forEach {
            assertFalse(config(true, it).session.requestsHdr10)
        }
    }

    @Test fun windowsOfferUsesCodedSizeAndReplyIsOneBit() {
        val wire = config(true, marker).session
        val raw = byteArrayOf(82,72,68,49,12,0,20,0,3,0,0,0,112,13,0,0,-96,5,0,0)
        assertEquals(Hdr10Offer.MAGIC, wire.normalizeInboundControl(raw))
        val offer = Hdr10Offer.decode(raw)
        assertEquals(Hdr10Offer(3,3440,1440), offer)
        assertEquals(1, offer.select(3))
        assertEquals(2, offer.select(2))
        assertEquals(0, offer.select(Protocol.CODEC_BIT_H264))
        assertThrows(IllegalArgumentException::class.java) { offer.reply(3) }
        val reply = wire.encodeControl(offer.reply(2))
        assertEquals(12, reply[4].toInt())
        assertEquals(2, reply[8].toInt())
        assertEquals(Hdr10Offer.STOP, Hdr10Offer.decode(offer.reply(0)))
        for (bad in listOf(raw.copyOf(19), raw.copyOf().apply { this[12] = 1 }, raw.copyOf().apply { this[8] = 4 })) {
            assertThrows(IllegalArgumentException::class.java) { Hdr10Offer.decode(bad) }
        }
    }
}
