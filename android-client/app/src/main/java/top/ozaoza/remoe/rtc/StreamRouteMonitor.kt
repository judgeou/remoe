package top.ozaoza.remoe.rtc

import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.os.Handler
import android.os.SystemClock

/** Observe, never request or bind a network. All state except wifi is main-thread only. */
internal class StreamRouteMonitor(private val manager: ConnectivityManager) : ConnectivityManager.NetworkCallback() {
    @Volatile var wifi = false
        private set
    private var current: Network? = null
    private var oldWifi: Network? = null
    private var leftWifiAt: Long? = null
    private var cellular = false

    fun start(handler: Handler) = manager.registerDefaultNetworkCallback(this, handler)
    fun stop() = manager.unregisterNetworkCallback(this)

    fun newSession() {
        oldWifi = if (wifi) current else null
        leftWifiAt = null
    }

    private fun leaveWifi() {
        if (wifi) leftWifiAt = SystemClock.elapsedRealtime()
        wifi = false
        cellular = false
    }

    override fun onAvailable(network: Network) {
        if (network != current) leaveWifi()
        current = network
    }

    override fun onLost(network: Network) {
        if (network != current) return
        leaveWifi()
        current = null
    }

    override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) {
        if (network != current) return
        val direct = caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN)
        val valid = caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED)
        if (direct && valid && caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) {
            wifi = true
            cellular = false
            oldWifi = network
            leftWifiAt = null
        } else {
            leaveWifi()
            cellular = direct && valid && caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)
            if (!direct) newSession()
        }
    }

    // Called only on a possibly stalled link, never synchronously in a network callback.
    fun switchTime(): Long? {
        val lost = leftWifiAt ?: return null
        val old = oldWifi ?: return null
        if (!cellular || SystemClock.elapsedRealtime() - lost !in 0L..8000L) return null
        return runCatching {
            lost.takeIf { manager.activeNetwork == current && manager.getNetworkCapabilities(old) == null }
        }.getOrNull()
    }
}
