package top.ozaoza.remoe.binding

import okhttp3.HttpUrl
import okhttp3.MediaType
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.Request
import okhttp3.RequestBody
import okhttp3.RequestBody.Companion.toRequestBody
import okio.BufferedSink
private val managedJson = "application/json; charset=utf-8".toMediaType()
internal const val MANAGED_HOST_BUSY = "Host is already in use"

/** Display only: a cached host row never authorizes or confirms a takeover. */
enum class HostConnectionPolicy(val label: String, val action: String) {
    PROTECT("保护现有连接", "连接"),
    REPLACE("允许新连接接管", "连接并接管"),
    TAKEOVER("每次确认后接管", "连接 / 申请接管"),
    UNKNOWN("", "连接");

    companion object {
        fun fromWire(value: Any?): HostConnectionPolicy = when (value) {
            "protect" -> PROTECT
            "replace" -> REPLACE
            "takeover" -> TAKEOVER
            else -> UNKNOWN
        }
    }
}

/** Only expose known protocol errors, never arbitrary server text or a takeover ID. */
internal class HostInviteConflict(error: Any?) : java.io.IOException(
    when (error) {
        MANAGED_HOST_BUSY -> MANAGED_HOST_BUSY
        "Host is offline" -> "主机离线"
        else -> "主机连接请求冲突 (409)"
    },
) {
    val waitingForHost = error == MANAGED_HOST_BUSY || error == "Host is offline"
    val occupied = error == MANAGED_HOST_BUSY
}

/** Per invite chain, called serially on the main thread. Fast probes do not spend
 * the normal long-tail budget while the previous Host is still being released. */
internal class InviteRetryWindow(
    private val automatic: Boolean,
    private val handover: Boolean = false,
) {
    private var probes = 0

    fun delayMs(attempt: Int, error: Throwable): Long? {
        if (automatic && error is HostInviteConflict && error.waitingForHost && probes < 8) {
            probes++
            if (handover && probes <= 4) return 650L
            return 2_000L
        }
        val normalAttempt = attempt - probes
        if (normalAttempt >= 12) return null
        return minOf(4_000L * normalAttempt, 20_000L)
    }
}

internal sealed interface ManagedHostConnectResult {
    class Invite(val value: String) : ManagedHostConnectResult

    // No data-class toString, saved state, or exception carries this transient credential.
    class Confirmation private constructor(private var pending: Pending?) : ManagedHostConnectResult {
        private class Pending(val takeoverId: String, val server: HttpUrl, val hostId: String, val bearer: String)

        fun discard() { pending = null }

        fun consumeRequest(): Request? {
            val confirmation = pending ?: return null
            discard()
            return Request.Builder().url(confirmation.server.managedHostUrl(confirmation.hostId, "takeover"))
                .header("Authorization", "Bearer ${confirmation.bearer}")
                .post(managedOneShotBody("""{"takeoverId":"${confirmation.takeoverId}"}""")).build()
        }

        companion object {
            private val idPattern = Regex("[A-Za-z0-9_-]{32}")

            fun fromConflict(
                code: Int, reconnect: Boolean, error: Any?, id: Any?, server: HttpUrl, hostId: String, bearer: String,
            ): Confirmation? =
                if (code == 409 && !reconnect && error == MANAGED_HOST_BUSY && id is String && idPattern.matches(id)) {
                    Confirmation(Pending(id, server, hostId, bearer))
                } else {
                    null
                }
        }
    }
}

private fun managedOneShotBody(json: String): RequestBody {
    val body = json.toRequestBody(managedJson)
    return object : RequestBody() {
        override fun contentType(): MediaType? = body.contentType()
        override fun contentLength(): Long = body.contentLength()
        override fun writeTo(sink: BufferedSink) = body.writeTo(sink)
        override fun isOneShot(): Boolean = true
    }
}

private fun HttpUrl.managedHostUrl(hostId: String, action: String) = newBuilder()
    .addPathSegments("api/client/hosts").addPathSegment(hostId).addPathSegment(action).build()

internal fun managedHostReconnect(automatic: Boolean, attempt: Int): Boolean = automatic || attempt > 1

internal fun managedHostConnectRequest(server: HttpUrl, hostId: String, bearer: String, reconnect: Boolean) =
    Request.Builder().url(server.managedHostUrl(hostId, "connect").newBuilder()
        // Both forms are understood by the server, even if a proxy drops custom headers.
        .apply { if (reconnect) setQueryParameter("reconnect", "1") else removeAllQueryParameters("reconnect") }.build())
        .header("Authorization", "Bearer $bearer")
        .apply { if (reconnect) header("X-Remoe-Reconnect", "1") }
        .post(if (reconnect) "{}".toRequestBody(managedJson) else managedOneShotBody("{}")).build()
