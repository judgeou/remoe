package top.ozaoza.remoe.settings

import android.content.Context
import androidx.core.content.edit
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.VideoRateControl
import top.ozaoza.remoe.rtc.OpusSdp

data class VideoConnectionSettings(
    val fps: Int = 60,
    val bitrateMbps: Int = 20,
    val scalePercent: Int = 100,
    val rateControl: VideoRateControl = VideoRateControl.CBR,
    val quality: Int = 28,
    /**
     * ★ 0.7.32: 连上之后，如果主机此刻有实体屏，就自动请求它把虚拟屏开起来并切过去。
     *
     * Why this is a choice rather than the default: on this machine "a physical monitor is attached"
     * is the normal state, and a live virtual display widens the desktop and pushes windows onto a
     * screen nobody can see. Whether that cost is worth paying depends on whether the user is away
     * from the machine — which only the user knows. (`--manage-vdd` takes the virtual display down
     * while a physical monitor is attached for exactly that reason.)
     *
     * ★ Default OFF = the behaviour everything had before: connecting shows the physical screen.
     * Tick it and every connection asks for the virtual screen instead.
     */
    val autoOpenVirtualDisplay: Boolean = false,
    /**
     * ★★ 0.7.33: 画不画那个跟着手指走的**虚拟光标**（默认画，= 一直以来的行为）。
     *
     * 两头不能都画指针：勾着的时候由本客户端自己画一个（位置从触摸推出来，这正是让一台
     * 无头主机的桌面在手机上能用的东西），而主机那边就不能再把系统光标合成进画面 ——
     * 否则会出现**两个**光标（用户 2026-09-30 报的"两个都有"，出现在拖动窗口的时候，
     * 因为那正是 DWM 把光标合成进桌面的几帧）。
     *
     * ★ 不勾 = 让画面里带**真实光标**（形状、热点、大小都是系统的）。这在"虚拟屏当副屏"
     *   以外的场合更直观：你看到的就是主机屏幕上那个指针。
     */
    val showVirtualCursor: Boolean = true,
    /** 虚拟光标的大小，百分比（100% = 一直以来的 38×52dp）。只影响勾上时的自绘光标。 */
    val virtualCursorScalePercent: Int = 100,
    /**
     * ★★ 0.7.34: 自绘的虚拟光标是否**跟随主机上报的真实光标位置**（默认关 = 跟手指）。
     *
     * 关着的时候光标跟手指走（零延迟的手感，这是直接触屏体验的来源）。开着之后，不指点时
     * 光标显示主机上真实光标的位置 —— 人在电脑前用实体鼠标、远程端只是"看"的时候，
     * 就能看到指针在哪。
     *
     * ★ 用户 2026-09-30 明确选的语义：**触摸时切回跟手指**，松手后回到真实位置。
     */
    val virtualCursorFollowsSystem: Boolean = false,
    val audioBitrateKbps: Int = OpusSdp.DEFAULT_BITRATE_KBPS,
) {
    init {
        require(fps in 1..240)
        require(bitrateMbps in 1..1000)
        require(scalePercent in 10..100)
        require(quality in 1..51)
        OpusSdp.bitrateBps(audioBitrateKbps)
        // ★ 30% 还能看出是个箭头；200% 在手机上已经相当大。超范围的值会让光标被裁掉或
        //   变成一个点，而那是"设置看起来没生效"最难看的一种。
        require(virtualCursorScalePercent in MIN_VIRTUAL_CURSOR_PERCENT..MAX_VIRTUAL_CURSOR_PERCENT) {
            "virtual cursor scale out of range: $virtualCursorScalePercent"
        }
    }

    fun toClientConfig(): ClientConfig = ClientConfig(
        fpsNum = fps,
        bitrateBps = bitrateMbps * 1_000_000,
        scalePercent = scalePercent,
        // ★ CLIENT_FLAG_DISPLAY_MODES belongs here rather than being added later:
        // the Host validates the flag list while reading this Config and only
        // sends its DisplayModes report to a client that asked for it. Omit it
        // and the resolution panel stays empty forever with nothing to explain
        // why.
        // ★ CLIENT_FLAG_CODEC_SELECTION belongs here for the same reason CLIENT_FLAG_DISPLAY_MODES
        // does: the Host validates the flag list while reading this Config, and only waits for the
        // codec report from a client that asked for the feature. Omit it and the Host silently keeps
        // using its default codec — with nothing anywhere explaining why the choice never applied.
        // ★ CLIENT_FLAG_STREAM_STATUS: the Host only sends its StreamStatus telemetry (bitrate
        // targets, and — on 0.8.7+ — the per-frame encode time) to a client that asks for it.
        // Declaring it here is what makes the encode-time readout possible at all.
        // ★ CLIENT_FLAG_CURSOR_STATE: 主机只在客户端声明它时才上报系统光标位置。
        //   恒声明（而不是"开了跟随才声明"）是为了让设置**即时生效** —— 声明发生在 ClientConfig
        //   里，按需声明就等于"改完必须重连"。这个位是主机最老的能力位之一（项目第一份快照里
        //   就有），所以不存在"旧主机会拒掉整个 Config"的风险。
        flags = Protocol.CLIENT_FLAG_CLIPBOARD_TEXT or Protocol.CLIENT_FLAG_DISPLAY_MODES or
            Protocol.CLIENT_FLAG_CODEC_SELECTION or Protocol.CLIENT_FLAG_STREAM_STATUS or
            Protocol.CLIENT_FLAG_CURSOR_STATE,
        rateControl = rateControl,
        quality = if (rateControl == VideoRateControl.FIXED_QUALITY) quality else 0,
    )

    companion object {
        /** 30% 还看得出是个箭头；200% 在手机上已经相当大。 */
        const val MIN_VIRTUAL_CURSOR_PERCENT = 30
        const val MAX_VIRTUAL_CURSOR_PERCENT = 200
        const val DEFAULT_VIRTUAL_CURSOR_PERCENT = 100
    }
}

class VideoSettingsStore(context: Context) {
    private val preferences = context.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    /**
     * SharedPreferences key for [loadCodecMask].
     *
     * Kept here rather than in a companion because this is the only setting this store holds outside
     * [VideoConnectionSettings] — it is not a stream parameter: the codec travels in its own message
     * next to the config, not inside it.
     */
    private val codecMaskKey = "codec_mask"

    /**
     * Which codecs the user is willing to receive, as a `Protocol.CODEC_BIT_*` mask.
     *
     * ★ Defaults to "all", which describes exactly what the client did before this setting existed:
     * the Host still picks from the intersection, so an untouched installation negotiates the same
     * way it always did. The picker narrows it only when the user asks for something specific.
     */
    fun loadCodecMask(): Int = preferences.getInt(codecMaskKey, Protocol.ALL_CODEC_BITS) and
        Protocol.ALL_CODEC_BITS

    fun saveCodecMask(mask: Int) {
        preferences.edit().putInt(codecMaskKey, mask and Protocol.ALL_CODEC_BITS).apply()
    }

    // Independent opt-ins; changing the rate control or a legacy session must not erase them.
    var weakNetwork: Boolean
        get() = preferences.getBoolean("weak_network", false)
        set(value) { preferences.edit { putBoolean("weak_network", value) } }

    var dynamicResolution: Boolean
        get() = preferences.getBoolean("dynamic_resolution", false)
        set(value) { preferences.edit { putBoolean("dynamic_resolution", value) } }

    var autoHdr10: Boolean
        get() = preferences.getBoolean("auto_hdr10", false)
        set(value) { preferences.edit { putBoolean("auto_hdr10", value) } }

    fun load(): VideoConnectionSettings = runCatching {
        VideoConnectionSettings(
            fps = preferences.getInt(KEY_FPS, 60),
            bitrateMbps = preferences.getInt(KEY_BITRATE_MBPS, 20),
            scalePercent = preferences.getInt(KEY_SCALE_PERCENT, 100),
            rateControl = VideoRateControl.valueOf(
                preferences.getString(KEY_RATE_CONTROL, VideoRateControl.CBR.name)
                    ?: VideoRateControl.CBR.name,
            ),
            quality = preferences.getInt(KEY_QUALITY, 28),
            audioBitrateKbps = preferences.getInt(KEY_AUDIO_BITRATE, OpusSdp.DEFAULT_BITRATE_KBPS),
            // ★ 0.7.32: `false` on disk for an install that predates the setting ⇒ the old
            // behaviour, which is exactly what "default off" has to mean.
            autoOpenVirtualDisplay = preferences.getBoolean(KEY_AUTO_OPEN_VIRTUAL_DISPLAY, false),
            // ★ 老安装读不到 ⇒ true ⇒ 画虚拟光标 ⇒ 正是"默认 = 老行为"。
            showVirtualCursor = preferences.getBoolean(KEY_SHOW_VIRTUAL_CURSOR, true),
            virtualCursorScalePercent = preferences.getInt(
                KEY_VIRTUAL_CURSOR_SCALE,
                VideoConnectionSettings.DEFAULT_VIRTUAL_CURSOR_PERCENT,
            ),
            // ★ 老安装读不到 ⇒ false ⇒ 跟手指 ⇒ 正是"默认 = 老行为"。
            virtualCursorFollowsSystem = preferences.getBoolean(KEY_VIRTUAL_CURSOR_FOLLOWS, false),
        )
    }.getOrDefault(VideoConnectionSettings())

    fun save(settings: VideoConnectionSettings) {
        preferences.edit()
            .putInt(KEY_FPS, settings.fps)
            .putInt(KEY_BITRATE_MBPS, settings.bitrateMbps)
            .putInt(KEY_SCALE_PERCENT, settings.scalePercent)
            .putString(KEY_RATE_CONTROL, settings.rateControl.name)
            .putInt(KEY_QUALITY, settings.quality)
            .putInt(KEY_AUDIO_BITRATE, settings.audioBitrateKbps)
            .putBoolean(KEY_AUTO_OPEN_VIRTUAL_DISPLAY, settings.autoOpenVirtualDisplay)
            .putBoolean(KEY_SHOW_VIRTUAL_CURSOR, settings.showVirtualCursor)
            .putInt(KEY_VIRTUAL_CURSOR_SCALE, settings.virtualCursorScalePercent)
            .putBoolean(KEY_VIRTUAL_CURSOR_FOLLOWS, settings.virtualCursorFollowsSystem)
            .apply()
    }

    private companion object {
        const val PREFERENCES_NAME = "video_connection_settings"
        const val KEY_FPS = "fps"
        const val KEY_BITRATE_MBPS = "bitrate_mbps"
        const val KEY_SCALE_PERCENT = "scale_percent"
        const val KEY_RATE_CONTROL = "rate_control"
        const val KEY_QUALITY = "quality"
        const val KEY_AUDIO_BITRATE = "audio_bitrate_kbps"
        const val KEY_AUTO_OPEN_VIRTUAL_DISPLAY = "auto_open_virtual_display"
        const val KEY_SHOW_VIRTUAL_CURSOR = "show_virtual_cursor"
        const val KEY_VIRTUAL_CURSOR_SCALE = "virtual_cursor_scale_percent"
        const val KEY_VIRTUAL_CURSOR_FOLLOWS = "virtual_cursor_follows_system"
    }
}
