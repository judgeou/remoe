package top.ozaoza.remoe.rtc

import org.junit.Assert.*
import org.junit.Test

class RemotePlaybackTest {
    @Test fun noAudioUntilNegotiatedAndMuteDoesNotChangeTheOffer() {
        val playback = RemotePlayback(false)
        val calls = mutableListOf<Boolean>()
        assertFalse(playback.change(true) { calls.add(it) })
        assertFalse(playback.available)
        assertTrue(playback.negotiated { calls.add(it) })
        assertTrue(playback.enabled)
        assertTrue(playback.change(false) { calls.add(it) })
        assertFalse(playback.enabled)
        assertTrue(playback.available)
        assertTrue(playback.change(true) { calls.add(it) })
        assertEquals(listOf(true, false, true), calls)
    }

    @Test fun mutedReconnectNeverBrieflyPlaysAndCanBeUnmuted() {
        val playback = RemotePlayback(true)
        val calls = mutableListOf<Boolean>()
        assertTrue(playback.negotiated { calls.add(it) })
        assertFalse(playback.enabled)
        assertTrue(calls.isEmpty())
        assertTrue(playback.change(true) { calls.add(it) })
        assertEquals(listOf(true), calls)
    }

    @Test fun failedNativeTogglePreservesLastWorkingState() {
        val playback = RemotePlayback(false)
        assertFalse(playback.negotiated { error("not ready") })
        assertFalse(playback.enabled)
        assertTrue(playback.change(true) { })
        assertFalse(playback.change(false) { error("closed") })
        assertTrue(playback.enabled)
    }
}
