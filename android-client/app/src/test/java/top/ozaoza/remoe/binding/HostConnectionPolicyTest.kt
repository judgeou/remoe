package top.ozaoza.remoe.binding

import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.Request
import okio.Buffer
import org.junit.Assert.*
import org.junit.Test
import top.ozaoza.remoe.signaling.isManagedConnectionReplacement
import top.ozaoza.remoe.signaling.ReplacementOwner

class HostConnectionPolicyTest {
    private val site = "https://policy.invalid/tenant/".toHttpUrl()

    @Test fun serverPolicyOnlyLabelsTheActionAndUnknownHostsStayUsable() {
        assertEquals(HostConnectionPolicy.PROTECT, HostConnectionPolicy.fromWire("protect"))
        assertEquals(HostConnectionPolicy.REPLACE, HostConnectionPolicy.fromWire("replace"))
        assertEquals(HostConnectionPolicy.TAKEOVER, HostConnectionPolicy.fromWire("takeover"))
        for (invalid in listOf(null, 1, "TAKEOVER", "replace ")) {
            assertEquals(HostConnectionPolicy.UNKNOWN, HostConnectionPolicy.fromWire(invalid))
        }
    }

    @Test fun lateReplacementOnlyStopsRecoveryForItsOwnSession() {
        val owner = ReplacementOwner()
        val original = Any()
        val next = Any()
        owner.bind(original)
        assertTrue(owner.matches(original)) // persists while the media session is torn down
        owner.clear() // disconnect or a fresh manual connection
        assertFalse(owner.matches(original))
        owner.bind(original)
        owner.bind(next) // recovery already established a different session
        assertFalse(owner.matches(original))
        assertTrue(owner.matches(next))
    }

    @Test fun recoveryNeverTakesOverOrChangesTheFullProbeSchedule() {
        for ((automatic, switched) in listOf(true to true, true to false, false to false)) {
            val retry = InviteRetryWindow(automatic, switched)
            val probes = when {
                switched -> List(4) { 650L } + List(4) { 2000L }
                automatic -> List(8) { 2000L }
                else -> emptyList()
            }
            val expected = probes + listOf(4000L, 8000L, 12000L, 16000L) + List(7) { 20000L }
            for (attempt in 1..expected.size + 1) {
                val reconnect = managedHostReconnect(automatic, attempt)
                val req = managedHostConnectRequest(site, "pc", "synthetic", reconnect)
                val flag = if (automatic || attempt > 1) "1" else null
                assertEquals(flag, req.header("X-Remoe-Reconnect"))
                assertEquals(flag, req.url.queryParameter("reconnect"))
                assertEquals(expected.getOrNull(attempt - 1), retry.delayMs(attempt, HostInviteConflict(MANAGED_HOST_BUSY)))
            }
        }
    }

    @Test fun onlyHandoverGetsFourShortProbesWithoutChangingAuthorizationOrBudget() {
        val fast = InviteRetryWindow(automatic = true, handover = true)
        val busy = HostInviteConflict(MANAGED_HOST_BUSY)
        for (i in 1..4) assertEquals(650L, fast.delayMs(i, if (i == 1) busy else HostInviteConflict("Host is offline")))
        assertEquals(2000L, fast.delayMs(5, busy))
        assertEquals(4000L, InviteRetryWindow(false, true).delayMs(1, busy))
        assertEquals(4000L, InviteRetryWindow(true, true).delayMs(1, HostInviteConflict("unknown")))
    }

    @Test fun rapidRetryOnlyForExplicitAutomaticHostConflicts() {
        for (error in listOf(MANAGED_HOST_BUSY, "Host is offline")) {
            val busy = HostInviteConflict(error)
            val retry = InviteRetryWindow(automatic = true)
            for (attempt in 1..8) assertEquals(2000L, retry.delayMs(attempt, busy))
            assertEquals(4000L, retry.delayMs(9, busy))
            assertEquals(20000L, retry.delayMs(19, busy))
            assertNull(retry.delayMs(20, busy))
            assertEquals(4000L, InviteRetryWindow(false).delayMs(1, busy))
        }
    }

    @Test fun unknownConflictDoesNotEchoServerBodyOrAccelerateManualRetry() {
        val hidden = HostInviteConflict("private server response")
        assertFalse(hidden.message.orEmpty().contains("private"))
        assertEquals("主机离线", HostInviteConflict("Host is offline").message)
        for (automatic in listOf(true, false)) {
            val retry = InviteRetryWindow(automatic)
            assertEquals(4000L, retry.delayMs(1, hidden))
            assertEquals(8000L, retry.delayMs(2, java.io.IOException(MANAGED_HOST_BUSY)))
            assertNull(retry.delayMs(12, hidden))
        }
    }

    @Test fun recoveryCatchesAReleasedHostWithoutWaitingForTwelveSecondBackoff() {
        val retry = InviteRetryWindow(automatic = true)
        var ms = 0L
        var attempt = 1
        while (ms < 14_100L) {
            val request = managedHostConnectRequest(site, "id", "synthetic", managedHostReconnect(true, attempt))
            assertEquals("1", request.header("X-Remoe-Reconnect"))
            ms += requireNotNull(retry.delayMs(attempt++, HostInviteConflict(MANAGED_HOST_BUSY)))
        }
        assertTrue(ms - 14_100L <= 2_000L)
    }

    @Test fun onlyFirstManualRequestMayReplaceAnExistingConnection() {
        for ((automatic, attempt) in listOf(false to 1, false to 2, true to 1, true to 3)) {
            val request = managedHostConnectRequest(site, "id", "synthetic", managedHostReconnect(automatic, attempt))
            assertEquals("POST", request.method)
            assertEquals("/tenant/api/client/hosts/id/connect", request.url.encodedPath)
            assertEquals("{}", request.bodyText())
            assertEquals("Bearer synthetic", request.header("Authorization"))
            assertEquals(if (!automatic && attempt == 1) null else "1", request.header("X-Remoe-Reconnect"))
            assertEquals(!automatic && attempt == 1, request.body?.isOneShot())
        }
    }

    @Test fun onlyExactFirstManualBusyConflictCanBecomeAConfirmation() {
        val token = "Aa0_-".padEnd(32, 'x')
        assertNotNull(confirmation(token))
        assertNull(confirmation(token, code = 200))
        assertNull(confirmation(token, code = 401))
        assertNull(confirmation(token, reconnect = true))
        assertNull(confirmation(token, error = "Host is already in use!"))
        assertNull(confirmation(token, error = null))
        listOf(null, 123, token.dropLast(1), token + "x", token + 10.toChar(), "/" + token.drop(1), "é" + token.drop(1)).forEach {
            assertNull(confirmation(it))
        }
    }

    @Test fun confirmedCredentialIsBoundAndConsumedOnlyOnce() {
        val token = "Aa0_-".padEnd(32, 'x')
        val confirmation = checkNotNull(confirmation(token))
        assertFalse(confirmation.toString().contains(token))
        val request = checkNotNull(confirmation.consumeRequest())
        assertEquals("POST", request.method)
        assertEquals("/tenant/api/client/hosts/host%2F%E4%BE%8B/takeover", request.url.encodedPath)
        assertNull(request.url.query)
        assertFalse(request.toString().contains(token))
        assertEquals("Bearer original-login", request.header("Authorization"))
        assertNull(request.header("X-Remoe-Reconnect"))
        assertTrue(checkNotNull(request.body).isOneShot())
        assertEquals("""{"takeoverId":"$token"}""", request.bodyText())
        assertNull(confirmation.consumeRequest())
    }

    @Test fun dismissedOrInvalidatedConfirmationCannotBeSubmitted() {
        val confirmation = checkNotNull(confirmation("x".repeat(32)))
        confirmation.discard()
        assertNull(confirmation.consumeRequest())
    }

    private fun confirmation(token: Any?, code: Int = 409, reconnect: Boolean = false, error: Any? = MANAGED_HOST_BUSY) =
        ManagedHostConnectResult.Confirmation.fromConflict(code, reconnect, error, token, site, "host/例", "original-login")

    @Test fun onlyTheExactReplacementCloseIsTerminal() {
        assertTrue(isManagedConnectionReplacement(4001, "Replaced by a newer connection"))
        assertFalse(isManagedConnectionReplacement(4000, "Replaced by a newer connection"))
        assertFalse(isManagedConnectionReplacement(4001, "Reclaimed by a newer connection"))
        assertFalse(isManagedConnectionReplacement(4001, "Host disconnected"))
        assertFalse(isManagedConnectionReplacement(4001, "Invite expired"))
    }

    private fun Request.bodyText(): String = Buffer().also { checkNotNull(body).writeTo(it) }.readUtf8()
}
