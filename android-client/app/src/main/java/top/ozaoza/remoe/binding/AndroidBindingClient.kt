package top.ozaoza.remoe.binding

import android.os.Build
import android.util.Base64
import okhttp3.Call
import okhttp3.Callback
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import org.json.JSONObject
import java.io.IOException
import java.security.SecureRandom
import top.ozaoza.remoe.auth.NativeTokens

data class BindingState(
    val bindingId: String,
    val status: String,
    val expiresAt: Long,
    val comparisonCode: String?,
)

data class ActiveBinding(
    val server: HttpUrl,
    val bindingId: String,
    val clientSecret: String,
)

data class DeviceChallenge(val ceremonyId: String, val challenge: String)
data class AccessGrant(val accessToken: String, val expiresIn: Int)
data class HostSummary(
    val id: String,
    val name: String,
    val online: Boolean,
    val policy: HostConnectionPolicy = HostConnectionPolicy.UNKNOWN,
)

class AndroidBindingClient(
    private val httpClient: OkHttpClient,
    private val serverStore: ServerSettingsStore,
) {
    private val jsonType = "application/json; charset=utf-8".toMediaType()
    private val oneShotHostClient = httpClient.newBuilder()
        .retryOnConnectionFailure(false).followRedirects(false).followSslRedirects(false).build()

    /**
     * 本次该用的信令服务器。
     *
     * 绑定时扫码得到的地址在有效认领回调中存进 [serverStore]，之后请求都跟着它走 ——
     * 换服务器只要扫新二维码，不必重新出包。
     * 只有「尚未绑定过任何服务器」时，才回退到 [DEFAULT_SERVER]。
     */
    internal val server: HttpUrl
        get() = ServerSelection.resolve(serverStore.current(), DEFAULT_SERVER)

    internal fun selectServer(server: HttpUrl) = serverStore.save(server)

    fun claim(invite: BindInvite, callback: (Result<Pair<ActiveBinding, BindingState>>) -> Unit) {
        val secret = createSecret()
        val body = JSONObject()
            .put("token", invite.token)
            .put("clientSecret", secret)
            .put("deviceName", Build.DEVICE.ifBlank { "Android device" })
            .put("deviceModel", "${Build.MANUFACTURER} ${Build.MODEL}".trim())
        val request = Request.Builder()
            .url(invite.server.newBuilder().addPathSegments("api/android/bind/claim").build())
            .post(body.toString().toRequestBody(jsonType))
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback) { json ->
            val state = parseState(json)
            ActiveBinding(invite.server, state.bindingId, secret) to state
        })
    }

    fun status(binding: ActiveBinding, callback: (Result<BindingState>) -> Unit) {
        val url = binding.server.newBuilder()
            .addPathSegments("api/android/bind/status")
            .addQueryParameter("id", binding.bindingId)
            .build()
        val request = Request.Builder().url(url)
            .header("Authorization", "Bearer ${binding.clientSecret}")
            .get()
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback, ::parseState))
    }

    fun registrationOptions(
        binding: ActiveBinding,
        callback: (Result<DeviceChallenge>) -> Unit,
    ) {
        val body = JSONObject().put("bindingId", binding.bindingId)
        postJson(
            binding.server, "api/android/device/register/options", body,
            binding.clientSecret, callback,
        ) { json -> DeviceChallenge(json.getString("ceremonyId"), json.getString("challenge")) }
    }

    fun verifyRegistration(
        binding: ActiveBinding,
        ceremonyId: String,
        deviceId: String,
        publicKey: String,
        signature: String,
        callback: (Result<NativeTokens>) -> Unit,
    ) {
        val body = JSONObject()
            .put("bindingId", binding.bindingId)
            .put("ceremonyId", ceremonyId)
            .put("deviceId", deviceId)
            .put("publicKey", publicKey)
            .put("signature", signature)
        postJson(
            binding.server, "api/android/device/register/verify", body,
            binding.clientSecret, callback, ::parseTokens,
        )
    }

    fun loginOptions(deviceId: String, targetServer: HttpUrl = server, callback: (Result<DeviceChallenge>) -> Unit) {
        postJson(
            targetServer,
            "api/android/device/login/options",
            JSONObject().put("deviceId", deviceId),
            null,
            callback,
        ) {
            DeviceChallenge(it.getString("ceremonyId"), it.getString("challenge"))
        }
    }

    fun verifyLogin(
        ceremonyId: String,
        deviceId: String,
        signature: String,
        targetServer: HttpUrl = server,
        callback: (Result<NativeTokens>) -> Unit,
    ) {
        val body = JSONObject()
            .put("ceremonyId", ceremonyId)
            .put("deviceId", deviceId)
            .put("signature", signature)
        postJson(
            targetServer, "api/android/device/login/verify", body, null, callback, ::parseTokens,
        )
    }

    fun refresh(refreshToken: String, targetServer: HttpUrl = server, callback: (Result<AccessGrant>) -> Unit) {
        postJson(
            targetServer,
            "api/client/token/refresh",
            JSONObject().put("refreshToken", refreshToken),
            null,
            callback,
        ) { json -> AccessGrant(json.getString("accessToken"), json.getInt("expiresIn")) }
    }

    fun hosts(accessToken: String, targetServer: HttpUrl = server, callback: (Result<List<HostSummary>>) -> Unit) {
        val request = Request.Builder()
            .url(targetServer.newBuilder().addPathSegments("api/client/hosts").build())
            .header("Authorization", "Bearer $accessToken")
            .get()
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback) { json ->
            val hosts = json.getJSONArray("hosts")
            List(hosts.length()) { index ->
                val host = hosts.getJSONObject(index)
                HostSummary(
                    host.getString("id"), host.getString("name"), host.getBoolean("online"),
                    HostConnectionPolicy.fromWire(host.opt("connectionPolicy")),
                )
            }
        })
    }

    internal fun connectHost(
        hostId: String,
        accessToken: String,
        reconnect: Boolean,
        targetServer: HttpUrl = server,
        callback: (Result<ManagedHostConnectResult>) -> Unit,
    ) {
        val request = managedHostConnectRequest(targetServer, hostId, accessToken, reconnect)
        val client = if (reconnect) httpClient else oneShotHostClient
        client.newCall(request).enqueue(managedHostCallback(callback) { response ->
            if (response.code == 409) {
                val json = managedResponseJson(response)
                val error = json?.opt("error")
                ManagedHostConnectResult.Confirmation.fromConflict(
                    response.code, reconnect, error, json?.opt("takeoverId"),
                    targetServer, hostId, accessToken,
                ) ?: throw HostInviteConflict(error)
            } else {
                ManagedHostConnectResult.Invite(managedInvite(response))
            }
        })
    }

    internal fun confirmHostTakeover(request: Request, callback: (Result<String>) -> Unit): Call =
        oneShotHostClient.newCall(request).also { it.enqueue(managedHostCallback(callback, ::managedInvite)) }

    private fun managedInvite(response: Response): String {
        if (response.code != 200) throw IOException("主机连接请求失败 (${response.code})")
        return (managedResponseJson(response)?.opt("invite") as? String)?.takeIf { it.isNotBlank() }
            ?: throw IOException("服务器未返回有效邀请")
    }

    // Never surface this response body or JSON parser errors in a toast or diagnostics.
    private fun managedResponseJson(response: Response): JSONObject? =
        runCatching { JSONObject(response.body.string()) }.getOrNull()

    private fun <T> managedHostCallback(callback: (Result<T>) -> Unit, parse: (Response) -> T) = object : Callback {
        override fun onFailure(call: Call, e: IOException) = callback(Result.failure(IOException("无法请求主机连接")))

        override fun onResponse(call: Call, response: Response) {
            callback(runCatching { response.use(parse) })
        }
    }

    fun logout(refreshToken: String, targetServer: HttpUrl = server, callback: (Result<Unit>) -> Unit) {
        postJson(
            targetServer,
            "api/client/logout",
            JSONObject().put("refreshToken", refreshToken),
            null,
            callback,
        ) { Unit }
    }

    private fun <T> postJson(
        server: HttpUrl,
        path: String,
        body: JSONObject,
        bearer: String?,
        callback: (Result<T>) -> Unit,
        transform: (JSONObject) -> T,
    ) {
        val request = Request.Builder()
            .url(server.newBuilder().addPathSegments(path).build())
            .apply { if (bearer != null) header("Authorization", "Bearer $bearer") }
            .post(body.toString().toRequestBody(jsonType))
            .build()
        httpClient.newCall(request).enqueue(jsonCallback(callback, transform))
    }

    private fun <T> jsonCallback(
        callback: (Result<T>) -> Unit,
        transform: (JSONObject) -> T,
    ) = object : Callback {
        override fun onFailure(call: Call, error: IOException) = callback(Result.failure(error))

        override fun onResponse(call: Call, response: Response) {
            response.use {
                try {
                    val json = JSONObject(it.body.string())
                    if (!it.isSuccessful) throw IOException(json.optString("error", "请求失败 (${it.code})"))
                    callback(Result.success(transform(json)))
                } catch (error: Exception) {
                    callback(Result.failure(error))
                }
            }
        }
    }

    private fun parseState(json: JSONObject) = BindingState(
        bindingId = json.getString("bindingId"),
        status = json.getString("status"),
        expiresAt = json.getLong("expiresAt"),
        comparisonCode = json.optString("comparisonCode").ifBlank { null },
    )

    private fun parseTokens(json: JSONObject) = NativeTokens(
        accessToken = json.getString("accessToken"),
        refreshToken = json.getString("refreshToken"),
        expiresIn = json.getInt("expiresIn"),
    )

    private fun createSecret(): String {
        val bytes = ByteArray(32).also(SecureRandom()::nextBytes)
        return Base64.encodeToString(bytes, Base64.URL_SAFE or Base64.NO_WRAP or Base64.NO_PADDING)
    }

    companion object {
        /**
         * 兜底地址：只在**尚未绑定过任何服务器**时使用。
         * 绑定之后一律跟着 [ServerSettingsStore] 里记录的地址走（见 [server]）——
         * 所以换服务器不必改这里、也不必重新出包。
         */
        val DEFAULT_SERVER: HttpUrl = "https://remoe.oza-oza.top/".toHttpUrl()
    }
}
