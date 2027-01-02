package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.ClockSyncCodec
import top.ozaoza.remoe.protocol.ClockSyncRequest
import top.ozaoza.remoe.protocol.ClockSyncResponse
import top.ozaoza.remoe.protocol.Protocol

class LinkLivenessTest {
    private val link = LinkLiveness()
    private fun send(ms: Long) = link.request(ms).also(link::sent)
    private fun reply(r: ClockSyncRequest) = ClockSyncResponse(r.sequence, r.clientSendUs, 10uL, 11uL)
    private fun establish() {
        val hello = send(0)
        assertEquals(0x524D4801u, hello.sequence)
        assertTrue(link.reply(reply(hello), 100))
    }

    @Test fun noFastTimeoutForUnsupportedHostOrUnmatchedResponse() {
        val hello = send(0)
        assertFalse(link.reply(reply(hello.copy(clientSendUs = 10uL)), 30))
        for (i in 1..12) assertEquals(LinkLiveness.HELLO, send(i * 1000L).sequence)
        assertFalse(link.reply(reply(hello), 12001))
        assertFalse(link.silent(12002, 0))
    }

    @Test fun validatedPairedClockUsesExistingWireAndZeroReservedBytes() {
        establish()
        val wire = PairedWire.prepareConfig(ClientConfig(flags = 0x3b), PairedWire.Answer.PAIRED).session
        val request = send(1000)
        assertEquals(0x524D48F1u, request.sequence)
        val packet = wire.encodeControl(ClockSyncCodec.encodeRequest(request))
        assertEquals(24, packet.size)
        assertEquals(12, packet[4].toInt())
        assertEquals(Protocol.CLOCK_SYNC_MAGIC, wire.normalizeInboundControl(packet))
        assertEquals(request, ClockSyncCodec.decodeRequest(packet))
        val response = wire.encodeControl(ClockSyncCodec.encodeResponse(reply(request)))
        assertEquals(40, response.size)
        assertEquals(Protocol.CLOCK_SYNC_MAGIC, wire.normalizeInboundControl(response))
        assertEquals(reply(request), ClockSyncCodec.decodeResponse(response))
    }

    @Test fun silenceRequiresFiveSentProbesAndNoInboundVideoOrControl() {
        establish()
        for (i in 1..5) send(i * 1000L)
        assertFalse(link.silent(5099, 0))
        assertTrue(link.silent(5100, 0))
        assertFalse(link.silent(5100, 5090))
        link.received(5100)
        assertFalse(link.silent(5100, 0))
    }

    @Test fun idleDesktopWithRepliesDoesNotTimeOut() {
        establish()
        for (i in 1..30) {
            val t = i * 1000L
            val request = send(t)
            link.reply(reply(request), t + 200)
            assertFalse(link.silent(t + 300, 0))
        }
    }

    @Test fun schedulerSleepAndUnsentProbesDoNotCountAsLoss() {
        establish()
        for (i in 1..4) send(i * 1000L)
        for (i in 5..10) link.request(i * 1000L)
        assertFalse(link.silent(10000, 0))
        send(30000)
        assertFalse(link.silent(30000, 0))
    }

    @Test fun onlyConfirmedSwitchAcceleratesAndLiveVideoOrEchoKeepsSession() {
        establish()
        repeat(3) { send(1000L * (it + 1)) }
        assertFalse(link.silent(3000, 400))
        assertFalse(link.silent(3000, 400, switchedAt = 501))
        assertTrue(link.silent(3000, 400, switchedAt = 500))
        assertFalse(link.silent(3000, 510, switchedAt = 500))
        link.received(3050)
        assertFalse(link.silent(3200, 510, switchedAt = 500))
    }

    @Test fun wifiUsesHalfSecondTicksButNormalGraceStillApplies() {
        establish()
        assertFalse(link.due(499, true))
        assertTrue(link.due(500, true))
        assertFalse(link.due(500, false))
        assertTrue(link.due(1000, false))
        repeat(7) { send(500L * (it + 1)) }
        assertFalse(link.silent(3500, 0))
    }
}
