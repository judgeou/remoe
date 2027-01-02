package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test

class IceHandoverTest {
    @Test fun openDataChannelAndTwoReadyMessagesSendAckWithoutAnyOtherEvent() {
        // Actual failing sequence: ICE gathering stays active and the mobile client waits
        // for a remote ACK that never arrives. Send our own ACK first.
        val bootstrap = IceBootstrap()
        assertFalse(bootstrap.takeAck())
        bootstrap.localReady = true
        assertFalse(bootstrap.takeAck())
        bootstrap.remoteReady = true
        assertTrue(bootstrap.takeAck())
        assertFalse(bootstrap.takeAck())
    }

    @Test fun earlyRemoteReadyDoesNotBypassLocalReadyOrCauseDuplicateAck() {
        val bootstrap = IceBootstrap()
        bootstrap.remoteReady = true
        assertFalse(bootstrap.takeAck())
        bootstrap.localReady = true
        assertTrue(bootstrap.takeAck())
        bootstrap.remoteReady = true
        assertFalse(bootstrap.takeAck())
    }

    @Test fun disconnectHasOneBoundedWindowAndOneFallback() {
        val state = IceHandover()
        val ticket = checkNotNull(state.begin(100))
        assertNull(state.begin(3000))
        assertTrue(state.pending(100 + IceHandover.GRACE_MS - 1))
        assertFalse(state.pending(100 + IceHandover.GRACE_MS))
        assertTrue(state.expire(ticket))
        assertFalse(state.expire(ticket))
    }

    @Test fun recoveryAndCloseInvalidateTheOldTimer() {
        val state = IceHandover()
        val first = checkNotNull(state.begin(100))
        state.clear()
        assertFalse(state.pending(101))
        val next = checkNotNull(state.begin(200))
        assertFalse(state.expire(first))
        assertTrue(state.pending(500))
        state.clear()
        assertFalse(state.expire(next))
    }
}
