package top.ozaoza.remoe

import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.content.pm.ActivityInfo
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.media.AudioManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.Editable
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.text.InputType
import android.text.TextWatcher
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.activity.result.contract.ActivityResultContracts
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import org.webrtc.RendererCommon
import org.webrtc.VideoSink
import org.webrtc.VideoTrack
import top.ozaoza.remoe.auth.AndroidDeviceProtocol
import top.ozaoza.remoe.auth.DeviceIdentityStore
import top.ozaoza.remoe.auth.NativeSessionStore
import top.ozaoza.remoe.binding.ActiveBinding
import top.ozaoza.remoe.binding.AndroidBindingClient
import top.ozaoza.remoe.binding.BindInviteParser
import top.ozaoza.remoe.binding.BindingState
import top.ozaoza.remoe.binding.HostSummary
import top.ozaoza.remoe.binding.HostConnectionPolicy
import top.ozaoza.remoe.binding.HostInviteConflict
import top.ozaoza.remoe.signaling.ReplacementOwner
import top.ozaoza.remoe.binding.ManagedHostConnectResult
import top.ozaoza.remoe.binding.managedHostReconnect
import top.ozaoza.remoe.binding.InviteRetryWindow
import top.ozaoza.remoe.binding.QrScannerActivity
import top.ozaoza.remoe.binding.ServerSettingsStore
import top.ozaoza.remoe.input.AndroidKeyMapper
import top.ozaoza.remoe.input.CappedLinearLayout
import top.ozaoza.remoe.input.LongPressDragRoot
import top.ozaoza.remoe.input.OnScreenKeyboardView
import top.ozaoza.remoe.input.readoutWidthSample
import top.ozaoza.remoe.input.RemoteActionBar
import top.ozaoza.remoe.input.RemoteActionButton
import top.ozaoza.remoe.input.RemoteActionIcon
import top.ozaoza.remoe.input.RemoteCursorView
import top.ozaoza.remoe.input.RemoteDirectTouchController
import top.ozaoza.remoe.input.RemoteKeySender
import top.ozaoza.remoe.input.RemoteKeyboardController
import top.ozaoza.remoe.input.RemoteKeyboardView
import top.ozaoza.remoe.input.RemoteStreamGeometry
import top.ozaoza.remoe.input.RemoteTouchController
import top.ozaoza.remoe.input.RemoteViewportController
import top.ozaoza.remoe.input.ShortcutPanelView
import top.ozaoza.remoe.input.SystemInputEcho
import top.ozaoza.remoe.input.TextMirrorDelta
import top.ozaoza.remoe.input.ViewportTransform
import top.ozaoza.remoe.input.ViewportReplay
import top.ozaoza.remoe.input.classifyViewportReplay
import top.ozaoza.remoe.rtc.RtcCodecProbe
import top.ozaoza.remoe.rtc.RtcPerformanceStats
import top.ozaoza.remoe.rtc.RtcRuntime
import top.ozaoza.remoe.clipboard.ClipboardPanel
import top.ozaoza.remoe.protocol.ClipboardHistory
import top.ozaoza.remoe.protocol.CodecSupport
import top.ozaoza.remoe.protocol.DisplayModes
import top.ozaoza.remoe.protocol.DisplayTargets
import top.ozaoza.remoe.rtc.OpusSdp
import top.ozaoza.remoe.rtc.RtcSession
import top.ozaoza.remoe.rtc.SessionDisplays
import top.ozaoza.remoe.rtc.SessionResumePolicy
import top.ozaoza.remoe.rtc.StreamRouteMonitor
import top.ozaoza.remoe.rtc.TextureViewVideoRenderer
import top.ozaoza.remoe.rtc.Hdr10Support
import top.ozaoza.remoe.signaling.ConnectionInvite
import top.ozaoza.remoe.signaling.InviteParser
// Aliased because android.text.InputType is already imported in this file for
// the EditText helpers, and the two would otherwise collide.
import top.ozaoza.remoe.protocol.ClientConfig
import top.ozaoza.remoe.protocol.InputType as RemoteInputType
import top.ozaoza.remoe.protocol.Protocol
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.protocol.StreamHeader
import top.ozaoza.remoe.protocol.VideoCodec
import top.ozaoza.remoe.protocol.VideoRateControl
import top.ozaoza.remoe.settings.ActionBarSettings
import top.ozaoza.remoe.settings.GestureSettings
import top.ozaoza.remoe.settings.GestureSettingsStore
import top.ozaoza.remoe.settings.KeyboardSettings
import top.ozaoza.remoe.settings.PerformancePanelSettings
import top.ozaoza.remoe.settings.SessionUiSettingsStore
import top.ozaoza.remoe.settings.ShortcutSettings
import top.ozaoza.remoe.settings.ShortcutSettingsStore
import top.ozaoza.remoe.settings.VideoConnectionSettings
import top.ozaoza.remoe.settings.VideoSettingsStore
import top.ozaoza.remoe.ui.Hdr10VideoLayer
import java.util.Locale
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

class MainActivity : ComponentActivity(), RtcSession.Observer {
    private val probeExecutor = Executors.newSingleThreadExecutor()
    private lateinit var app: RemoeApplication
    private lateinit var remoteRoot: LongPressDragRoot
    private lateinit var remoteVideoLayer: FrameLayout
    private lateinit var remoteTouchLayer: RemoteKeyboardView
    private val hardwareKeyboard = RemoteKeyboardController { session?.sendInput(it) == true }
    private var renderer: TextureViewVideoRenderer? = null
    private var hdr10VideoLayer: Hdr10VideoLayer? = null
    private var streamGeometry = RemoteStreamGeometry()
    private lateinit var remoteCursor: RemoteCursorView
    private var touchController: RemoteTouchController? = null
    private lateinit var inviteInput: EditText
    private lateinit var fpsInput: EditText
    private lateinit var bitrateInput: EditText
    private lateinit var scaleInput: EditText
    private lateinit var qualityInput: EditText
    private lateinit var audioBitrateInput: EditText
    private lateinit var receiveAudio: CheckBox
    private lateinit var rateControlButton: Button
    private lateinit var weakNetworkCheck: CheckBox
    private lateinit var dynamicResolutionCheck: CheckBox
    private lateinit var statusView: TextView
    private lateinit var diagnosticsView: TextView
    private lateinit var connectButton: Button
    private lateinit var disconnectButton: Button
    private lateinit var codecProbeButton: Button
    private lateinit var scanBindButton: Button
    private lateinit var deviceLoginButton: Button
    private lateinit var bindingHintView: TextView
    private lateinit var bindingStatusView: TextView
    private lateinit var hostListView: LinearLayout
    private var nativeAuthEpoch = 0L
    private var hostListEpoch = 0L
    private var hostRows = emptyList<HostSummary>()
    private var takeoverUiEpoch = 0L
    private val replacementOwner = ReplacementOwner()
    private var manualInvitePending = false
    private var takeoverDialog: AlertDialog? = null
    private var takeoverConfirmation: ManagedHostConnectResult.Confirmation? = null
    private var takeoverCall: okhttp3.Call? = null
    private lateinit var controlPanel: ScrollView
    private lateinit var remoteToolbar: RemoteActionBar
    private lateinit var performanceButton: RemoteActionButton
    private lateinit var soundButton: RemoteActionButton
    private lateinit var scrollStepButton: RemoteActionButton
    /** 触屏/旋转 carry a mode, and their labels hide themselves — the highlight is the only cue. */
    private lateinit var touchModeButton: RemoteActionButton
    private lateinit var rotationButton: RemoteActionButton
    /**
     * The performance overlay.
     *
     * A layout rather than one TextView because the user asked the readout to use the width of the
     * screen: on a tablet and in landscape the old single column used a sliver of the top band and
     * left the rest empty. [renderPerformanceStats] fills it, grid-style.
     */
    private lateinit var performancePanel: CappedLinearLayout
    private lateinit var onScreenKeyboard: OnScreenKeyboardView
    private lateinit var shortcutPanel: ShortcutPanelView
    private lateinit var remoteInputPanel: LinearLayout
    private lateinit var systemInput: EditText

    /**
     * Delivery feedback for the type-in panel, shown **inside the panel**.
     *
     * Deliberately not the status line on the control panel: that panel is GONE for the whole remote
     * session, so a failure printed there was invisible exactly when it mattered. Typing then looked
     * like "nothing happens", with no way to tell whether the app had sent anything at all.
     */
    private lateinit var typingStatusView: TextView
    private var remoteKeySender: RemoteKeySender? = null
    private var directTouchController: RemoteDirectTouchController? = null

    /**
     * Which input mode the user is in: direct touch, or trackpad.
     *
     * ★ Initialised from [GestureSettings.directInput] (whose default is **true** — the user asked
     *   for direct touch on a fresh install, 2026-10-05) rather than hard-coded to trackpad mode.
     *
     * ★ It is deliberately **not** reset anywhere in the session lifecycle. It is the user's chosen
     *   mode, not per-connection state: an earlier revision cleared it in `leaveRemoteMode()` while
     *   leaving the button's highlight lit, which produced "the button says touch, the behaviour is
     *   trackpad, click it again" after every disconnect (0.7.18, archived rule 118).
     */
    private var directInputMode: Boolean = GestureSettings.DEFAULT_DIRECT_INPUT
    private var keyboardVisible = false
    private var shortcutPanelVisible = false
    private var systemInputVisible = false
    /**
     * Latest mode report from the Host, or null before one arrives.
     *
     * Kept rather than shown on arrival: the picker is a dialog the user opens on demand, and it has
     * to open with the newest list even when the report was received long before.
     */
    private var displays = SessionDisplays()
    private val displayModes get() = displays.modes
    private var screenDialog: AlertDialog? = null
    private val clipboardPanel by lazy { ClipboardPanel(this) }
    private var clipboardEditor: AlertDialog? = null

    /**
     * Latest clipboard history from the Host; null = none received yet in this session.
     *
     * ★ Kept while the panel is closed: reopening shows the last list immediately instead of an
     * empty dialog while the Host re-sends. It is replaced wholesale and bounded by the protocol
     * (≤50 entries / ≤10 MB), so holding it costs nothing.
     */
    private var clipboardHistory: top.ozaoza.remoe.protocol.ClipboardHistory? = null

    /** The open clipboard-history dialog, or null. Its list is rebuilt when a new history arrives. */
    private var clipboardHistoryDialog: AlertDialog? = null

    /** What the Host can encode, or null before it reports. Read by the codec picker. */
    private var codecSupport: top.ozaoza.remoe.protocol.CodecSupport? = null

    /** Characters confirmed sent during the current type-in session, shown as delivery feedback. */
    private var typedCharacters = 0

    /**
     * What the desktop has already been told the type-in field contains.
     *
     * The field is a *mirror* of the remote text, so the difference between this and the field's
     * current contents is exactly the edit still owed to the desktop: appended characters are typed,
     * a removed tail becomes that many backspaces. Because the baseline is expressed in the field's
     * own terms — and never cleared mid-session — it cannot silently drift out of step with what the
     * user sees, which is what makes the IME's own delete key work against the desktop too.
     *
     * ★ This holds the **visible** text only. An empty box actually contains the invisible keep-alive
     *   sentinel (see [SystemInputEcho]); that character is never part of the baseline, so it can
     *   never be typed on the PC or counted as a real edit.
     */
    private var systemInputMirror = ""

    /**
     * Whether the type-in field currently holds [SystemInputEcho.SENTINEL].
     *
     * Needed to tell "the IME deleted a normal character" from "the IME deleted the keep-alive
     * sentinel". The latter leaves the visible text unchanged, so the mirror diff alone cannot see
     * it — yet it must become one backspace on the desktop.
     */
    private var systemInputHoldsSentinel = false

    /**
     * Guards the echo trim against being mistaken for a user edit.
     *
     * Shortening the field to keep it from growing unbounded fires the same `TextWatcher`; without
     * this flag that pass would look like "the user deleted the front of the text" and would send a
     * burst of backspaces for characters the desktop is supposed to keep.
     */
    private var trimmingSystemInput = false

    /**
     * Where the remote pointer currently sits, as a **normalised** (0..65535) pair.
     *
     * The protocol carries pointer position as a fraction of the desktop, which is why the same pair
     * lands on different *screen* pixels whenever the picture is re-fitted. Keeping the last pair
     * here lets the on-screen marker be **re-drawn** from the new geometry after a relayout — and
     * "re-drawn" is the operative word: a relayout must never notify the host, because the host
     * implements a pointer move by physically moving the real cursor on the PC.
     */
    private var lastRemotePointer: Pair<Int, Int>? = null

    /**
     * Last screen pixel the overlay cursor was placed at — diagnostics only.
     *
     * Shown in the performance panel next to the normalised pointer it was derived from, so a report
     * of "the two cursors disagree" can be checked against concrete numbers instead of a description.
     */
    private var lastCursorPixel: Pair<Float, Float>? = null

    /**
     * Portrait viewing mode: the **Activity's orientation** is flipped to portrait, the way a desktop
     * remote-control viewer does it. The picture itself is never turned — the upright phone simply
     * gives the desktop the short side as its width, so the desktop fills the screen edge to edge and
     * stays upright and readable.
     */
    private var displayRotated = false

    /**
     * The zoom + pan the user had before the connection dropped, kept so a reconnect can give it back.
     *
     * ## Why this exists
     *
     * Going to the background, or the screen turning off, costs the session — and rebuilding it builds
     * a **new** [RemoteViewportController], whose transform starts at contain-fit. Without this, every
     * return from the background dropped the user back to the full desktop, no matter how far they had
     * zoomed into the part they were working on. The user has to find that corner of the screen again
     * every time, which is the sort of thing that makes a remote app feel broken rather than merely
     * reconnecting.
     *
     * ## In memory only, on purpose
     *
     * The user's ask was "restore it when the screen topology and resolution are the same as before
     * the reconnect", and that is exactly a statement about **this** session's continuity. Writing it
     * to disk would also restore a view captured minutes or days ago against a desktop that has
     * certainly moved on, which is a worse surprise than starting from fit. A process the system
     * killed has, by definition, lost the state the user was asking to keep.
     *
     * ## What makes it valid
     *
     * The snapshot carries the desktop size and the screen box it was taken against
     * ([ViewportTransform.ViewportState.matches]); [restoreViewportAfterReconnect] re-checks both
     * against what the new session actually reports, and falls back to contain-fit when they differ.
     */
    private var savedViewportState: ViewportTransform.ViewportState? = null
    private var pendingViewportRestore: ViewportTransform.ViewportState? = null

    // ── 连接时的横/竖屏判定 ────────────────────────────────────────────────────────────────
    private var sensorManager: SensorManager? = null
    private var gravitySensor: Sensor? = null

    /**
     * 设备此刻是否被**竖着握**。
     *
     * ★ 不能用 `resources.configuration.orientation`：这个 Activity 在进入远程会话前锁竖屏、
     *   会话中锁横屏或竖屏，所以它报回来的永远是"我要求的方向"，而不是"用户怎么拿的"。
     * ★ 也不能只用 `OrientationEventListener`：它给的是相对**设备自然方向**的旋转角，
     *   而"自然方向"在手机上是竖、在部分平板上是横 —— 再用它推横竖就得先判断自然方向，
     *   又多一层会出错的假设。
     * ★ 重力分量没有这两个问题：`|y| >= |x|` 就是"屏幕的长边朝上"，与自然方向、与方向锁定都无关。
     */
    private var deviceHeldUpright = true

    private val gravityListener = object : SensorEventListener {
        override fun onSensorChanged(event: SensorEvent) {
            if (event.values.size < 2) return
            val x = event.values[0]
            val y = event.values[1]
            // 平放时两个分量都接近 0，拿噪声改判只会让结果抖：保持上一次的结论。
            if (abs(x) < GRAVITY_FLAT_THRESHOLD && abs(y) < GRAVITY_FLAT_THRESHOLD) return
            deviceHeldUpright = abs(y) >= abs(x)
        }

        override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) = Unit
    }
    private lateinit var developerPanel: LinearLayout
    private lateinit var bindingClient: AndroidBindingClient
    private lateinit var deviceIdentityStore: DeviceIdentityStore
    private lateinit var nativeSessionStore: NativeSessionStore
    private lateinit var videoSettingsStore: VideoSettingsStore

    /**
     * ★ 0.7.32: 开始界面「设置」里的「存在实体屏时默认开启虚拟屏」。
     *
     * 缓存成字段，而不是用到时再读 SharedPreferences —— 因为 `connect()` 重建
     * [VideoConnectionSettings] 时**只读 UI 控件**（FPS/码率那几个输入框），必须有人把这个
     * 值带进去。★ 加了字段却漏掉那个构造点，就会被静默重置成默认值 —— 这个项目在"加了字段
     * 忘了另一处"上已经栽过 8 次（铁律 115）。
     */
    private var autoOpenVirtualDisplayEnabled = false


    /** ★ 0.7.33: 画不画虚拟光标，以及它多大（同 VideoConnectionSettings 里的字段）。 */
    private var showVirtualCursor = true
    private var virtualCursorScalePercent =
        VideoConnectionSettings.DEFAULT_VIRTUAL_CURSOR_PERCENT

    /** ★ 0.7.34: 虚拟光标是否跟随**主机上报的真实光标位置**（默认关 = 跟手指）。 */
    private var virtualCursorFollowsSystem = false

    /** 最近一次"本机指点"的时刻（elapsedRealtime）。见 [onLocalPointerMoved] / [onCursorState]。 */
    private var lastLocalPointerAt = 0L

    /**
     * ★ 0.7.34: 本地指点之后多久之内不采纳主机上报的光标位置。
     *
     * ★ 用**时间窗**而不是"手指是否按着"的布尔：手指按住不动时本地位置本来就不变，窗口一过、
     *   主机的上报恰好就是那个位置（客户端早把 MOUSE_MOVE 发过去了），**光标不会跳**。
     *   一个布尔反而要多跟踪一套触摸状态，而那套状态已经有两处在维护了。
     */
    private val localPointerHoldMillis = 200L

    /**
     * 本会话已经告诉过主机的"要不要把系统光标合成进画面"那个值；null = 还没说。
     *
     * ★ 每个会话都要重新说一次（主机的状态是会话级的，从"客户端没说过"开始），
     *   所以它在 [clearSessionPanels] 里被清空。
     */
    private var cursorCompositingSentFor: Boolean? = null
    private lateinit var gestureSettingsStore: GestureSettingsStore
    private lateinit var sessionUiSettingsStore: SessionUiSettingsStore
    private lateinit var shortcutSettingsStore: ShortcutSettingsStore

    /** The action column's sizes and timeouts, kept here so the settings panel can re-apply live. */
    private var actionBarSettings = ActionBarSettings()

    /** Which lines the performance overlay shows. */
    private var performancePanelSettings = PerformancePanelSettings()

    /** The last stats pushed by the session, so a settings change can re-render immediately. */
    private var lastPerformanceStats = RtcPerformanceStats()

    /** 上次记进日志的面板尺寸行，避免每秒刷一行；见 [verifyPerformancePanelSize]。 */
    private var lastPanelSizeLogged: String? = null

    /**
     * 正在被拖动的那个浮层；拖动期间"归位"方法一律不生效。
     *
     * ★★ 为什么必须有这个闸门（2026-09-30，用户报"**第一次拖动跟手，之后每次都是直接跳到目标
     *   位置**"）：[restoreToolbarPosition] / [restorePerformancePanelPosition] 会在
     *   **布局变化**和**每帧渲染**时被调用，它们做的是
     *   `target.x = fraction * (rootW - w)` —— 把浮层**拉回上次保存的位置**。
     *   拖动中每帧都被它拉回去，视觉上就是"纹丝不动"，松手时才跳到目标位置。
     *   ⇒ **第一次拖动跟手，正是因为那时 fraction 还是 null**（方法提前 return）；
     *     第一次松手保存了 fraction 之后，之后每次拖动都被它按回去 —— 与现象完全吻合。
     */
    private var draggingOverlay: View? = null

    /**
     * The most recent stream header.
     *
     * The geometry readout needs the desktop size, and that is exactly what this carries — keeping a
     * copy means the readout does not depend on the renderer or the viewport being ready, which is
     * what made all three geometry lines vanish together (the user's report).
     */
    private var lastStreamHeader: StreamHeader? = null

    /**
     * 开始界面「编解码」栏的按钮，key = codec mask（「自动」= 全部允许）。
     *
     * Held so the selection can be re-highlighted without rebuilding the row: the row is built once,
     * while the stored choice changes on every tap.
     */
    private val codecChoiceButtons = mutableMapOf<Int, Button>()
    private val bindingHandler = Handler(Looper.getMainLooper())

    /**
     * ★★★ 0.7.35：**看门狗专用的线程**。
     *
     * 原来它跟别的定时任务一样挂在 [bindingHandler]（主线程）上 —— 而它要救的恰恰是
     * "**主线程被堵死**"这种情况，挂在主线程等于把救生圈跟落水的人绑在同一根管子上。
     *
     * 2026-10-02 真机现场证实了这一点：设的是 **12 秒**的看门狗，日志里却过了 **73 分钟**
     * 才响（`connection preparation stuck for 12000ms`），中间那段空白正是主线程被
     * `resetRtcRuntime() -> release()` 堵住的时间。
     */
    private val watchdogThread = android.os.HandlerThread("session-watchdog").apply { start() }
    private val watchdogHandler = Handler(watchdogThread.looper)

    /**
     * ★★ 一次性：**下一次连接准备不要重建运行时**。
     *
     * 用来断死循环 —— 若上一次准备正是卡在 `rebuildRuntimeAfterFailure()` 上，
     * 那么恢复路径再走一遍同样会卡在同一处（日志里的表现就是
     * "卡住 → 报一次 → 再卡住"无限循环）。跳过它，至少能先把会话建起来。
     */
    @Volatile
    private var skipRuntimeRebuildOnce = false
    private var activeBinding: ActiveBinding? = null
    private var bindingForeground = false
    private var session: RtcSession? = null
        set(value) {
            if (field !== value && field != null) clearSessionPanels()
            field = value
        }

    private fun clearSessionPanels() {
        displays = SessionDisplays()
        cursorCompositingSentFor = null
        codecSupport = null
        screenDialog?.dismiss()
        screenDialog = null
        clipboardPanel.dismiss()
        clipboardEditor?.dismiss()
        clipboardEditor = null
        clipboardHistoryDialog?.dismiss()
        clipboardHistoryDialog = null
        clipboardHistoryRenderer = null
        clipboardHistory = null
    }
    private var remoteTrack: VideoTrack? = null
    @Volatile private var remoteVideoSink: VideoSink? = null
    private var selectedRateControl = VideoRateControl.CBR
    private var showPerformanceStats = false
    private var remoteMenuExpanded = false
    private var remoteModeActive = false
    /**
     * ★★ 0.7.35：`@Volatile` —— 因为 [preparationWatchdog] 现在跑在**独立线程**上，
     * 而它要做的第一件事就是把这个闸门打开（否则用户的每次点击都会被 `connect()` 的守卫挡掉）。
     * **主线程被堵死时，这一步是整个 App 里唯一还能生效的抢救。**
     */
    @Volatile
    private var connectionPreparing = false

    // ── 切后台暂停 / 回前台自动恢复 ──────────────────────────────────────────────────────────
    /**
     * 一次连接所需的全部参数，用来在会话被后台掐断后恢复。
     *
     * ★★ 关键：**邀请不能重用。**
     *
     * 邀请（`remoe://bind?...&token=...`）是 host 侧生成、服务端核销的，**一次性且会过期**
     * （用户早就提醒过"二维码是会更新的"，我当时只把它当成二维码的说法记下了）。
     * 上一版自动恢复把存下来的旧邀请**又发了一遍**，服务端回 `error:invite-not-found`，
     * 客户端就显示成「邀请不存在、已经过期，或 Host 不在线」—— 真机上绝大部分"恢复"因此都是
     * 用户手动重连的。
     *
     * 所以恢复的正路是：**拿着 [hostId] 重新申请一份新邀请**（`POST …/android/hosts/{id}/connect`），
     * 这正是 `connectManagedHost` 在做的事。只有当这次连接压根不是账号流程（手工粘贴邀请）时，
     * 才退而使用 [invite] 本身。
     */
    private data class ConnectionRequest(
        val hostId: String?,
        val invite: ConnectionInvite,
        val config: ClientConfig,
        val audioBitrateKbps: Int?,
        val muted: Boolean = false,
    )

    private var lastConnection: ConnectionRequest? = null

    /** 用户当前**想要**连着。用户主动断开后置 false —— 那时不该有任何自动重连。 */
    private var userWantsConnected = false

    /** Activity 是否在前台。决定"会话死了"是当场报错还是留到回前台再恢复。 */
    @Volatile private var appInForeground = true
    @Volatile private var routes: StreamRouteMonitor? = null

    /** 回前台时恢复挂起或意外断开的会话。 */
    private var resumePending = false

    /**
     * **这次会话开始尝试连接**的时刻（单调时钟）。
     *
     * ★ 存在的理由：`lastFrameAtMs` 只能回答"最近一帧是何时"，它答不了
     *   "**这次会话从建立到现在过了多久**"。而"从未收到过帧"这件事需要后者才能判：
     *   旧判据要求 `lastFrame > 0` 才认定链路坏了，于是"连上但一帧都没来"的会话
     *   在回前台时被判成**健康**，于是永不重连 —— 正是用户报的那类黑屏。
     */
    private val sessionStartedAtMs = java.util.concurrent.atomic.AtomicLong(0)

    /**
     * 最近一次**真的收到 SDR 画面帧**的时刻（单调时钟），0 表示还没收到 SDR 帧。
     *
     * ★ 连接活跃性看 [lastPictureFrameAtMs]，也包括会话直接解码的 HDR10 画面。
     *
     * 原先只看会话对象的状态（`onError` 有没有来过 / `isClosed`），但**进程在后台被冻结时，
     * ICE 的超时回调根本不会被执行** —— 两边都还"以为"连着，状态判据永远是"健康"，
     * 于是永不重连，用户回来看到一张定格画面。
     *
     * 而"有没有帧"是用户能感知的那件事本身。host 侧是**按帧率持续发帧**的
     * （`encoder->encode()` 每个 tick 都跑，静止桌面也重编码上一帧），所以"超过几秒没有帧"
     * 就一定是链路坏了，不存在"桌面安静所以没帧"的误判。
     */
    private val lastFrameAtMs = java.util.concurrent.atomic.AtomicLong(0)

    /**
     * 渲染器**真的把一帧画出来了**（libwebrtc 的 render listener 回调）。
     *
     * ★ 必须和 [lastFrameAtMs] 分开看，它们是两件事：
     *   - `lastFrameAtMs` = 帧**解出来**了（sink 回调）；
     *   - 这一个 = 帧**画到屏幕上了**（EGL 渲染回调）。
     * 两者之间正是"EGL context 丢了 / 表面建不出来"会出问题的那一段：
     * 解码照常、sink 照常、画面全黑。上一版看门狗盯的是前者，所以对这种情况**永远不会触发**。
     */
    private val firstFrameDrawn = java.util.concurrent.atomic.AtomicBoolean(false)

    /**
     * 下一次 [startSession] 之前是否重建整个 WebRTC 运行时。
     *
     * 置位点只有"管线已经不可信"的几处：用户手动点连接、自动恢复、重试。
     * 正常连接与正常断开都不动它 —— 重建一次要几百毫秒。
     */
    private var resetRuntimeBeforeNextSession = false

    /**
     * 恢复重试的"代数"。每次取消（用户断开 / 退出）就 +1，让还没到期的那次重试作废。
     *
     * 用代数而不是 `removeCallbacks(runnable)`：恢复的重试是**一次性闭包**（带着那次的请求参数），
     * 没有一个固定的 runnable 引用可以撤。
     */
    private val resumeRetryGeneration = java.util.concurrent.atomic.AtomicInteger(0)

    /**
     * 用户想连着时，会话死掉后自动重连的次数计数。
     *
     * ★ 上限定在 [MAX_AUTO_RESUME_ATTEMPTS] 是为了防死循环：真连不上（host 没开、网络没了）时
     * 试两次就停、把原因显示出来，而不是无限重连。**收到第一帧就清零** —— 连接只要真恢复过一次，
     * 这就是一次全新的失败，配得上新的重试额度。
     */
    private val autoResumeAttempts = java.util.concurrent.atomic.AtomicInteger(0)

    /**
     * 「连上了却始终没有画面」的看门狗。
     *
     * ★ 真机上出现过这种状态：**不报错**。ICE 连上了、`StreamHeader` 也收到了，
     *   就是没有帧被画出来；"手动断开重连"同样黑屏，**只有杀掉进程重开**才恢复。
     *   既然那种坏状态不产生任何错误，就不能只靠错误路径去救 —— 得有东西主动发现
     *   "说好了要出画面，但画面没来"，并重建一次。
     *
     * 判据用本次渲染器是否实际绘制过；只解码出帧不算，也不是在检查后来是否卡顿。
     */
    private val firstFrameWatchdog = Runnable {
        if (!remoteModeActive || session == null) return@Runnable
        // ★ 判据是"**画出来了没有**"，而不是"解出来了没有"：
        //   解码正常但 EGL 表面建不出来时，sink 一直在来帧、画面却全黑 ——
        //   盯 `lastFrameAtMs` 的话这种情况永远触发不了（这正是上一版漏掉的）。
        if (firstFrameDrawn.get()) return@Runnable
        app.diagnosticLog.append(
            "lifecycle",
            "connected but nothing drawn after ${FIRST_FRAME_WATCHDOG_MS}ms " +
                "(decoded=${lastFrameAtMs.get() != 0L}); rebuilding the pipeline",
        )
        resumeConnectionNow("连上后一直没有画面")
    }

    /**
     * 「**卡在准备阶段**」的看门狗 —— [connectionPreparing] 的兜底。
     *
     * ★★ 2026-09-29 新增。它守的是一个**能让整个 App 失去反应**的状态：
     *
     *   `startSession` 先置 `connectionPreparing = true`，然后把真正的工作丢给
     *   [probeExecutor]（**单线程**）去跑 —— 而那个任务里会调 `rebuildRuntimeAfterFailure()`
     *   ⇒ `EglBase.release()`。这一步要跟 libwebrtc 的线程握手，**旧会话/旧渲染器的原生线程
     *   若还没收干净，它可以永远不返回**。
     *
     *   单线程 executor 一旦卡住，**后面所有排队的东西都永远排在它后面**：
     *   新的连接、编解码探测、重建 —— 一个都跑不了。而 `connectionPreparing` 停在 true，
     *   `connect()` 的第一行 `if (connectionPreparing) return` 会把用户的每一次点击
     *   **静默吃掉**。用户看到的就是：黑屏、点「断开/连接」毫无反应、退回选择界面也一样，
     *   **只有杀掉进程才恢复**（进程一死，executor 与这个标记才被重置）。
     *
     *   这类"没有任何错误、也没有任何反应"的状态，唯一能发现它的办法就是**自己盯超时**
     *   （与 [firstFrameWatchdog] 是同一个道理，铁律 81）。
     */
    private val preparationWatchdog = Runnable {
        if (!connectionPreparing) return@Runnable
        app.diagnosticLog.append(
            "lifecycle",
            "connection preparation stuck for ${PREPARATION_WATCHDOG_MS}ms; " +
                "session=${if (session == null) "none" else "present"}; forcing recovery",
        )
        // ★★★ 0.7.35：这一行现在跑在**独立线程**上（见 [watchdogThread]）。
        //   它是整个 App 里唯一还能在"主线程被堵死"时生效的抢救 ——
        //   闸门一开，用户的「连接 / 断开」就不再被 `connect()` 的守卫静默吃掉了。
        connectionPreparing = false
        // ★★ 断死循环：既然这次准备卡在"重建运行时"上，下一次就别再重建它了。
        //   否则恢复路径会一遍遍撞同一堵墙 —— 2026-10-02 现场日志里
        //   "卡住 → 报一次 → 再卡住"反复出现，就是这么来的。
        if (resetRuntimeBeforeNextSession) {
            skipRuntimeRebuildOnce = true
            resetRuntimeBeforeNextSession = false
            app.diagnosticLog.append(
                "lifecycle",
                "preparation stuck while rebuilding the runtime; skipping that rebuild next time",
            )
        }
        // 碰会话状态 / UI 的部分回到主线程做。
        // ★ 即使这一步排不进去也没关系 —— 上面那个闸门已经打开了（见注释）。
        postUi {
            if (session != null) return@postUi
            releaseSessionKeyboard()
            val dying = session
            session = null
            closeSessionOffMainThread(dying, "连接准备超时")
            releaseRemoteRenderer()
            if (userWantsConnected && lastConnection != null) {
                resumeConnectionNow("连接准备卡住")
            } else {
                finishFailedSession("连接准备超时，请重试")
            }
        }
    }

    /**
     * 后台超过这个时长就**主动挂起**会话。
     *
     * 短时间切出去（看条通知）不动它 —— 那点时间不值一次重连。
     */
    private val suspendWhenBackgrounded = Runnable {
        if (appInForeground || !userWantsConnected || session == null) return@Runnable
        if (session?.wasReplaced == true) {
            stopReplacedSession()
            return@Runnable
        }
        app.diagnosticLog.append(
            "lifecycle",
            "suspending: backgrounded for over ${BACKGROUND_SUSPEND_AFTER_MS}ms",
        )
        releaseSessionKeepingRemoteMode("后台挂起（长时间未回到前台）")
    }
    private val qrScannerLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        if (result.resultCode == RESULT_OK) {
            handleBindingQr(result.data?.getStringExtra(QrScannerActivity.EXTRA_RESULT).orEmpty())
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        volumeControlStream = AudioManager.STREAM_MUSIC
        app = application as RemoeApplication
        routes = runCatching {
            getSystemService(android.net.ConnectivityManager::class.java)?.let { manager ->
                StreamRouteMonitor(manager).also { it.start(bindingHandler) }
            }
        }.getOrNull()
        // ★ 服务器地址跟着绑定二维码走：扫码认领后由 client 存进 ServerSettingsStore，
        //   之后的 refresh/hosts/connect/login 都用它。见 AndroidBindingClient.server（2026-10-08）。
        bindingClient = AndroidBindingClient(app.httpClient, ServerSettingsStore(this))
        deviceIdentityStore = DeviceIdentityStore(this)
        nativeSessionStore = NativeSessionStore(this)
        videoSettingsStore = VideoSettingsStore(this)
        gestureSettingsStore = GestureSettingsStore(this)
        // ★ Loaded before anything reads `directInputMode`, because the touch button's highlight and
        //   the mode itself must both reflect what the user last chose (2026-10-05). A fresh install
        //   gets [GestureSettings.DEFAULT_DIRECT_INPUT] = direct touch.
        directInputMode = gestureSettingsStore.load().directInput
        sessionUiSettingsStore = SessionUiSettingsStore(this)
        actionBarSettings = sessionUiSettingsStore.loadActionBar()
        performancePanelSettings = sessionUiSettingsStore.loadPerformancePanel()
        shortcutSettingsStore = ShortcutSettingsStore(this)
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
        startOrientationTracking()

        remoteTouchLayer = RemoteKeyboardView(this).apply {
            isFocusable = false
            sendKey = ::sendHardwareKey
            onInputFocusLost = ::releaseHardwareKeys
        }
        remoteCursor = RemoteCursorView(this).apply { visibility = View.GONE }

        controlPanel = createControlPanel()
        // ★ The whole action column is one widget now (RemoteActionBar): glyph buttons on a uniform
        // rounded outline, a label that hides itself after a few seconds, auto-collapse, and — the
        // part that was actually broken — a scroll area that lets touches through wherever there is
        // no button. A plain ScrollView consumed every touch on that side of the screen, so the whole
        // right strip was dead to the desktop, portrait most of all.
        remoteToolbar = RemoteActionBar(this).apply {
            visibility = View.GONE
            // Sizes and both timeouts come from the user's settings, and are re-applied live when
            // the settings panel is edited (see applyActionBarSettings).
            applySettings(actionBarSettings)
        }
        // A long-press drag on the column publishes the new order; persistence stays here, so the
        // widget itself has no opinion about storage.
        remoteToolbar.onOrderChanged = { order ->
            applyActionBarSettings(actionBarSettings.copy(order = order))
        }
        // ★ 拖动设置面板里的滑块绝不能让 App 崩。外观类失败只记一行日志 —— 不弹 Toast，因为
        //   拖动是高频动作，弹窗会自己刷屏。
        remoteToolbar.problemSink = { message -> app.diagnosticLog.append("actionBar", message) }
        // Long press the column's menu button to carry the whole column elsewhere.
        installToolbarDrag()
        performanceButton = remoteToolbar.add("performance", RemoteActionIcon.PERFORMANCE, "性能") {
            setPerformanceStatsVisible(!showPerformanceStats)
        }
        scrollStepButton = remoteToolbar.add("scroll", RemoteActionIcon.SCROLL_SPEED, "滚轮速度") {
            showScrollStepPicker()
        }
        refreshScrollStepButton()
        remoteToolbar.add("keyboard", RemoteActionIcon.KEYBOARD, "键盘") { toggleOnScreenKeyboard() }
        remoteToolbar.add("shortcut", RemoteActionIcon.SHORTCUT, "快捷键") { toggleShortcutPanel() }
        touchModeButton = remoteToolbar.add("touch", RemoteActionIcon.TOUCH, "触屏") {
            setDirectInputMode(!directInputMode)
        }
        rotationButton = remoteToolbar.add("rotate", RemoteActionIcon.ROTATE, "旋转") {
            toggleDisplayRotation()
        }
        // Placed next to 旋转 because both are about the shape of the remote picture, not about
        // input: 旋转 turns the phone's view of it, this changes what the host actually renders.
        remoteToolbar.add("resolution", RemoteActionIcon.RESOLUTION, "分辨率") {
            showResolutionPicker()
        }
        // 「屏幕」= 换抓屏目标，与「分辨率」并列：两者都是"改变远端画面的形状/内容"。
        remoteToolbar.add("screen", RemoteActionIcon.SCREEN, "屏幕") { showDisplayPicker() }
        // 「编解码」和上面三个并列，但它改的是**下一次连接**：格式进了 SDP 与之后的每一个包，
        // 中途换需要重新协商，所以面板里明确写"重连生效"而不是假装当前会话会变。
        remoteToolbar.add("codec", RemoteActionIcon.CODEC, "编解码") { showCodecPicker() }
        soundButton = remoteToolbar.add("sound", RemoteActionIcon.MUTED, "声音") { toggleRemoteSound() }
        updateSoundButton()
        remoteToolbar.add("typing", RemoteActionIcon.TYPING, "打字") { openSystemInput() }
        // 剪贴板历史（host 0.8.15+）。放在「打字」旁边：两者都是"把文字搬来搬去"。
        remoteToolbar.add("clipboard", RemoteActionIcon.CLIPBOARD, "剪贴板") {
            showClipboardHistory()
        }
        remoteToolbar.add("disconnect", RemoteActionIcon.DISCONNECT, "断开") {
            disconnect("用户断开")
        }
        // ★★ 一层，不再套 ScrollView（2026-09-30 早）：0.7.24 试过"外层 + 滚动容器 + 内容容器"
        //   三层结构，想用滚动兜住"内容超上限"的情况。**但滚动容器按设计必须消费 `DOWN`**，
        //   于是面板盖住的地方**按钮和画面全按不到了** —— 正是 0.7.20 花一整轮修掉的
        //   "浮层挡触摸"回归。
        //   ⇒ 结论：**面板这块浮层不能吃掉落在它上面的触摸**（用户的原话："其它情况下应当以
        //     画面屏幕操作或按钮操作优先"）。真正需要滚动的场景没有出现（内容远小于上限），
        //     所以这里回到单层；面板的高度仍由 [CappedLinearLayout] 在测量层封顶。
        performancePanel = CappedLinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(10), dp(12), dp(10))
            setBackgroundColor(PANEL_BACKGROUND)
            visibility = View.GONE
            // ★ 封顶做在**测量**里：内容要多高给多高，只是不超过上限。
            //   以前是"超限就把 layoutParams.height 写死成上限"，一次超限就永久占满整块高度
            //   —— 那正是"性能面板占满整屏、下面一大片空背景"的来源。见 [CappedLinearLayout]。
            maxScreenHeightFraction = PANEL_MAX_SCREEN_FRACTION
        }
        // The overlay's long-press drag and its first render both happen after `remoteRoot` exists
        // — see the calls next to `setContentView` below.
        // The overlay's first render deliberately happens *after* `remoteRoot` exists — see the call
        // next to `setContentView`. It used to run here, before the root was built, and 0.7.16 read
        // `remoteRoot` from inside that call and died before its first screen. Rendering once the
        // root is in place removes the whole class of problem instead of guarding one access.

        remoteRoot = LongPressDragRoot(this).apply {
            setBackgroundColor(Color.BLACK)
            remoteVideoLayer = FrameLayout(this@MainActivity).apply {
                setBackgroundColor(Color.BLACK)
            }
            addView(remoteVideoLayer, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            ))
            addView(remoteTouchLayer, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            ))
            addView(remoteCursor, FrameLayout.LayoutParams(dp(38), dp(52), Gravity.TOP or Gravity.START))
            addView(controlPanel, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            ))
            addView(remoteToolbar, FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.END,
            ).apply { setMargins(dp(12), dp(12), dp(12), dp(12)) })
            addView(performancePanel, FrameLayout.LayoutParams(
                // ★★ WRAP_CONTENT（2026-09-30 早改）：原来写的是 MATCH_PARENT，理由是"面板要把
                //   读数铺满整宽，否则会被压回一列"。但用户的实际诉求相反 —— **面板不该横跨整屏**：
                //   它盖在画面上，铺满宽度就会压住右侧操作栏和画面。
                //   ⇒ 宽度交给内容。列数仍按**可用宽度**算（见 buildPerformancePanel），所以照样
                //     多列排布，只是面板本身只包住这些列，不再横跨整屏。
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.START,
            ).apply { setMargins(dp(12), dp(12), dp(12), dp(12)) })
        }
        setupRemoteInputViews()
        setContentView(remoteRoot)
        // ★ The overlay's first render, now that the root exists and the panel has been attached to
        //   it. Doing it here rather than where the panel is constructed is what lets the render path
        //   read the view tree freely — 0.7.16 ran it before `remoteRoot` was assigned and died.
        renderPerformanceStats(RtcPerformanceStats())
        // Long press the overlay to move it; let go near an edge and it snaps there.
        installPerformancePanelDrag()
        showStatus("登录后选择一台在线电脑")
        probeExecutor.execute {
            val hasDeviceKey = runCatching { deviceIdentityStore.current() != null }.getOrDefault(false)
            postUi { renderDeviceKeyAvailability(hasDeviceKey) }
        }
        restoreNativeSession()
        remoteRoot.addOnLayoutChangeListener { _, left, top, right, bottom, oldLeft, oldTop, oldRight, oldBottom ->
            if (!remoteModeActive) return@addOnLayoutChangeListener
            val width = right - left
            val height = bottom - top
            // ★ `oldBottom - oldTop`, not `oldTop - oldBottom`. The subtraction was the wrong way
            // round, so this compared a positive height against a negative number, was true on every
            // single layout pass, and made the branch below dead code. The picture was therefore
            // re-fitted on every layout — including the ones caused by a panel opening mid-gesture —
            // instead of only when the box genuinely changed.
            val changed = width != oldRight - oldLeft || height != oldBottom - oldTop
            val wasPortrait = oldBottom - oldTop > oldRight - oldLeft
            val nowPortrait = height > width
            if (changed && width > 1 && height > 1) {
                // The root changed size. Only a change of *shape* means the picture must be re-fitted
                // from scratch; a plain resize of the same shape keeps the user's zoom and pan.
                refreshRemoteViewport(force = wasPortrait != nowPortrait)
            } else {
                // Same size, so the geometry is unchanged; just re-apply it (cheap and idempotent)
                // and let the overlays re-measure against the real screen size.
                touchController?.viewport?.setRootSize(width, height)
                touchController?.viewport?.refresh()
                applyRemoteOverlaySizes()
            }
        }
    }

    private fun createControlPanel(): ScrollView {
        val storedVideoSettings = videoSettingsStore.load()
        // ★ 0.7.32: 设置区那个勾的初值来自存盘值（见 autoOpenVirtualDisplayEnabled 的注释）。
        autoOpenVirtualDisplayEnabled = storedVideoSettings.autoOpenVirtualDisplay
        showVirtualCursor = storedVideoSettings.showVirtualCursor
        virtualCursorScalePercent = storedVideoSettings.virtualCursorScalePercent
        virtualCursorFollowsSystem = storedVideoSettings.virtualCursorFollowsSystem
        inviteInput = editText(getString(R.string.invite_hint), InputType.TYPE_CLASS_TEXT).apply {
            isSingleLine = true
        }
        fpsInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.fps.toString())
        }
        bitrateInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.bitrateMbps.toString())
        }
        scaleInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.scalePercent.toString())
        }
        qualityInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.quality.toString())
        }
        audioBitrateInput = editText("", InputType.TYPE_CLASS_NUMBER).apply {
            setText(storedVideoSettings.audioBitrateKbps.toString())
        }
        selectedRateControl = storedVideoSettings.rateControl
        rateControlButton = secondaryButton("CBR").apply {
            setOnClickListener {
                selectedRateControl = if (selectedRateControl == VideoRateControl.CBR) {
                    VideoRateControl.FIXED_QUALITY
                } else {
                    VideoRateControl.CBR
                }
                renderRateControl()
            }
        }
        renderRateControl()
        statusView = textView(15f, Color.WHITE).apply { typeface = Typeface.DEFAULT_BOLD }
        diagnosticsView = textView(11f, Color.rgb(205, 214, 228)).apply {
            typeface = Typeface.MONOSPACE
            setTextIsSelectable(true)
            maxHeight = dp(180)
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
            // Tap to copy the whole log to the clipboard: the gesture trace is far too long to
            // select by hand, and "hold, scroll, email me the log" is the only way to diagnose a
            // wheel gesture that will not trigger on a real device.
            setOnClickListener {
                val clipboard = getSystemService(ClipboardManager::class.java)
                val payload = "${app.diagnosticLog.snapshot()}\n\nfile: ${app.diagnosticLog.path()}"
                clipboard?.setPrimaryClip(ClipData.newPlainText("remoe log", payload))
                showStatus("日志已复制到剪贴板（${payload.length} 字）")
            }
        }
        connectButton = primaryButton(getString(R.string.connect)).apply {
            setOnClickListener { withAudioChoice { connect(audioBitrateKbps = it) } }
        }
        disconnectButton = secondaryButton(getString(R.string.disconnect)).apply {
            isEnabled = false
            setOnClickListener { disconnect("用户断开") }
        }
        codecProbeButton = secondaryButton(getString(R.string.run_codec_probe)).apply {
            setOnClickListener { runCodecProbe() }
        }
        scanBindButton = primaryButton("扫描网页二维码").apply {
            setOnClickListener {
                qrScannerLauncher.launch(Intent(this@MainActivity, QrScannerActivity::class.java))
            }
        }
        deviceLoginButton = secondaryButton("使用本机密钥登录").apply {
            visibility = View.GONE
            setOnClickListener { loginWithDeviceKey() }
        }
        bindingHintView = textView(13f, Color.rgb(145, 154, 170)).apply {
            text = "在电脑浏览器打开你自己的信令站点并登录。点网页「添加 Host」，填写电脑上的配对码；" +
                "同一账号下每台电脑各配对一次。\n" +
                "点网页「绑定手机」生成二维码，用手机扫码后回网页核对并批准。每部手机单独扫一个新码。"
            visibility = View.GONE
        }
        bindingStatusView = textView(14f, Color.rgb(205, 214, 228))
        hostListView = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val accountActions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(secondaryButton("刷新").apply {
                setOnClickListener { loadHosts() }
            }, LinearLayout.LayoutParams(0, dp(52), 1f))
            addView(secondaryButton("退出账号").apply {
                setOnClickListener { logoutNativeSession() }
            }, LinearLayout.LayoutParams(0, dp(52), 1f).apply { marginStart = dp(8) })
        }

        val primaryVideoSettings = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(settingColumn("FPS", fpsInput), weightedColumn())
            addView(settingColumn("网络 Mbps", bitrateInput), weightedColumn(start = 8))
            addView(settingColumn("编码缩放 %", scaleInput), weightedColumn(start = 8))
        }
        val qualityVideoSettings = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(settingColumn("码控", rateControlButton), weightedColumn())
            addView(settingColumn("质量（小=好）", qualityInput), weightedColumn(start = 8))
        }
        val videoSettings = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(primaryVideoSettings, matchWrap())
            addView(qualityVideoSettings, matchWrap(top = 8))
            // 「编解码」与 FPS/码率并列：同样是"为这次连接选参数"，只不过它是单独一条消息
            // （不进 ClientConfig），而且**主机到底能不能编，要连上之后才知道** —— 那一句
            // 说明就写在栏位底下，免得用户以为选了没生效。
            addView(buildCodecChoiceRow(), matchWrap(top = 12))
            val soundPrefs = this@MainActivity.getSharedPreferences("remote_audio", MODE_PRIVATE)
            receiveAudio = CheckBox(this@MainActivity).apply {
                text = "接收电脑声音"
                isChecked = soundPrefs.getBoolean("receive", false)
                setTextColor(Color.rgb(225, 232, 240))
                isSaveEnabled = false
            }
            addView(LinearLayout(this@MainActivity).apply {
                orientation = LinearLayout.HORIZONTAL
                addView(receiveAudio, weightedColumn())
                val bitrate = settingColumn("Opus kbps", audioBitrateInput)
                bitrate.visibility = if (receiveAudio.isChecked) View.VISIBLE else View.GONE
                addView(bitrate, weightedColumn(start = 8))
                receiveAudio.setOnCheckedChangeListener { _, checked ->
                    soundPrefs.edit().putBoolean("receive", checked).apply()
                    bitrate.visibility = if (checked) View.VISIBLE else View.GONE
                }
            }, matchWrap(top = 6))
            addView(buildNetworkChoices(), matchWrap(top = 6))
            addView(textView(12f, Color.rgb(145, 154, 170)).apply {
                setText(R.string.paired_network_choices_hint)
            }, matchWrap())
        }
        val actions = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(connectButton, LinearLayout.LayoutParams(0, dp(52), 1f))
            addView(disconnectButton, LinearLayout.LayoutParams(0, dp(52), 1f))
        }
        developerPanel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(inviteInput, matchWrap(top = 10))
            addView(actions, matchWrap(top = 6))
            addView(codecProbeButton, matchWrap(top = 6))
            // ★★ 2026-09-29 加：把诊断日志**全文**放进剪贴板。
            //
            //   理由是这一轮的教训 —— "连不上"这件事的现场全在客户端，而 host 侧
            //   看不到任何东西（用户卡住时 host 日志一行都不动）。以前只能靠
            //   `diagnosticsView` 里那 200 行内存快照 + 用户截屏，关键的时序行一旦
            //   被后续刷掉就永远丢了（铁律 85：终结一条路径的每个分支都要留痕 —— 留了
            //   还要**能取出来**才算数）。
            addView(secondaryButton("复制诊断日志").apply {
                setOnClickListener {
                    val text = app.diagnosticLog.snapshot()
                    val clipboard = getSystemService(CLIPBOARD_SERVICE) as android.content.ClipboardManager
                    clipboard.setPrimaryClip(
                        android.content.ClipData.newPlainText("remoe diagnostics", text),
                    )
                    toast("已复制 ${text.lineSequence().count()} 行诊断日志")
                }
            }, matchWrap(top = 6))
            addView(diagnosticsView, matchWrap(top = 10))
            visibility = View.GONE
        }
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(28), dp(22), dp(36))
            addView(textView(34f, Color.WHITE).apply {
                text = "remoe"
                typeface = Typeface.DEFAULT_BOLD
            })
            addView(textView(14f, Color.rgb(145, 154, 170)).apply {
                text = "从手机安全连接你的电脑"
            }, matchWrap(top = 4))
            addView(textView(20f, Color.WHITE).apply {
                text = "账号"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(bindingHintView, matchWrap(top = 8))
            addView(scanBindButton, matchWrap(top = 12))
            addView(deviceLoginButton, matchWrap(top = 8))
            addView(bindingStatusView, matchWrap(top = 12))
            addView(textView(20f, Color.WHITE).apply {
                text = "视频参数"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(textView(12f, Color.rgb(145, 154, 170)).apply {
                text = "与 Web 端一致；固定质量模式下数值越小画质越高"
            }, matchWrap(top = 4))
            addView(videoSettings, matchWrap(top = 10))
            addView(textView(20f, Color.WHITE).apply {
                text = "我的电脑"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(accountActions, matchWrap(top = 8))
            addView(hostListView, matchWrap(top = 12))
            // ★★ 「设置」挪到「我的电脑」**后面**（2026-09-30，用户要求）：打开程序第一眼就是
            //   电脑列表、抬手就能点连接，不用先划过一屏设置项；设置改成"要用时再往下翻"。
            addView(textView(20f, Color.WHITE).apply {
                text = "设置"
                typeface = Typeface.DEFAULT_BOLD
            }, matchWrap(top = 30))
            addView(buildSessionUiSettingsSection(), matchWrap(top = 8))
            addView(statusView, matchWrap(top = 20))
            addView(secondaryButton("开发工具").apply {
                setOnClickListener {
                    developerPanel.visibility =
                        if (developerPanel.visibility == View.VISIBLE) View.GONE else View.VISIBLE
                }
            }, matchWrap(top = 28))
            addView(developerPanel)
        }
        return ScrollView(this).apply {
            setBackgroundColor(Color.rgb(8, 11, 16))
            isFillViewport = true
            addView(content)
        }
    }

    /**
     * 开始界面「视频参数」里的编解码选择栏。
     *
     * 与远程会话里的「编解码」弹窗**是同一个设置**（`VideoSettingsStore.codecMask`），只是提前
     * 到连接之前也能改：用户不必先连上一次、断开、再从工具栏里点弹窗。两处写的是同一个 key，
     * 所以任何一处改了，另一处看到的都是新值；要换格式仍然需要重连（格式进了 SDP 与之后的每个包）。
     *
     * ★「自动」= 允许全部（[Protocol.ALL_CODEC_BITS]），这正是这个设置出现之前的行为，所以没碰
     *   过这里的用户与旧版完全一致。主机最终从**双方都能编/能解**的交集里按优先级挑一个。
     * ★ 主机支持哪些格式，**连接之后**才由它上报；所以这里不做禁用，只在下面写一句说明 ——
     *   把"选不了"伪装成"不能用"会让用户以为设置没生效。
     */
    private fun buildCodecChoiceRow(): LinearLayout {
        val options = listOf(
            Protocol.ALL_CODEC_BITS to "自动",
            Protocol.CODEC_BIT_AV1 to "AV1",
            Protocol.CODEC_BIT_H265 to "H265",
            Protocol.CODEC_BIT_H264 to "H264",
        )
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(textView(12f, Color.rgb(145, 154, 170)).apply {
                text = "编解码（下次连接生效）"
            })
        }
        val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        options.forEachIndexed { index, (mask, name) ->
            val button = secondaryButton(name).apply {
                textSize = 14f
                minHeight = dp(44)
                setOnClickListener { applyCodecMask(mask) }
            }
            codecChoiceButtons[mask] = button
            buttons.addView(button, LinearLayout.LayoutParams(0, dp(44), 1f).apply {
                if (index > 0) marginStart = dp(6)
            })
        }
        row.addView(buttons, matchWrap(top = 6))
        row.addView(textView(11f, Color.rgb(145, 154, 170)).apply {
            text = "主机支持哪些格式，连接后才知道；不支持会自动退回双方都有的"
        }, matchWrap(top = 6))
        renderCodecChoice()
        return row
    }

    /** 选定一个编解码 mask：存下来 + 刷新高亮 + 给一句可读的反馈。 */
    private fun applyCodecMask(mask: Int) {
        videoSettingsStore.saveCodecMask(mask)
        renderCodecChoice()
        showStatus("编解码已设为 ${VideoCodec.describeMask(mask and Protocol.ALL_CODEC_BITS)}")
    }

    /** 按存下来的 mask 高亮选中项（绿底 = 当前选择）。 */
    private fun renderCodecChoice() {
        val selected = videoSettingsStore.loadCodecMask()
        for ((mask, button) in codecChoiceButtons) {
            val isSelected = mask == selected
            button.backgroundTintList = ColorStateList.valueOf(
                if (isSelected) Color.rgb(73, 220, 175) else Color.rgb(37, 46, 57),
            )
            button.setTextColor(
                if (isSelected) Color.rgb(6, 16, 13) else Color.rgb(225, 233, 240),
            )
        }
    }

    /**
     * 开始界面「设置」区：右侧按钮栏的时间/尺寸，以及性能面板显示哪些项。
     *
     * ★ 这些改的是**远程会话界面的外观**，不是流参数 —— 所以改完立刻生效（下一次连上时用新值），
     *   不像 FPS/码率那样必须写进 ClientConfig 交给 Host 才能落地。
     */
    private fun buildSessionUiSettingsSection(): LinearLayout {
        val rows = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            text = "右侧按钮栏（改完立刻生效，重连也保留）"
        })

        rows.addView(
            settingLine(
                label = "文字显示时间",
                min = 0,
                max = (ActionBarSettings.MAX_LABEL_VISIBLE_MILLIS / 1000).toInt(),
                current = (actionBarSettings.labelVisibleMillis / 1000).toInt(),
                format = { if (it == 0) "不显示" else "$it 秒" },
                onValue = { seconds ->
                    applyActionBarSettings(
                        actionBarSettings.copy(labelVisibleMillis = seconds * 1000L),
                    )
                },
                alwaysLabel = "一直显示",
                always = actionBarSettings.labelsNeverHide,
                onAlways = {
                    applyActionBarSettings(
                        actionBarSettings.copy(labelVisibleMillis = ActionBarSettings.LABEL_ALWAYS),
                    )
                },
            ),
            matchWrap(top = 10),
        )

        rows.addView(textView(11f, Color.rgb(145, 154, 170)).apply {
            text = "「一直显示」= 不会自动缩回，点屏幕也不会缩回"
        }, matchWrap(top = 4))

        rows.addView(
            settingLine(
                label = "按钮显示时间",
                min = (ActionBarSettings.MIN_COLLAPSE_MILLIS / 1000).toInt(),
                max = (ActionBarSettings.MAX_COLLAPSE_MILLIS / 1000).toInt(),
                current = (actionBarSettings.collapseMillis / 1000).toInt(),
                format = { "$it 秒" },
                onValue = { seconds ->
                    applyActionBarSettings(actionBarSettings.copy(collapseMillis = seconds * 1000L))
                },
                alwaysLabel = "一直显示",
                always = actionBarSettings.barNeverCollapses,
                onAlways = {
                    applyActionBarSettings(
                        actionBarSettings.copy(collapseMillis = ActionBarSettings.LABEL_ALWAYS),
                    )
                },
            ),
            matchWrap(top = 14),
        )
        rows.addView(textView(11f, Color.rgb(145, 154, 170)).apply {
            text = "按钮显示时间优先：整条收起后，文字设置不再生效"
        }, matchWrap(top = 4))

        rows.addView(
            settingLine(
                label = "按钮大小",
                min = ActionBarSettings.MIN_SCALE_PERCENT,
                max = ActionBarSettings.MAX_SCALE_PERCENT,
                current = actionBarSettings.scalePercent,
                format = { "$it%" },
                onValue = { applyActionBarSettings(actionBarSettings.copy(scalePercent = it)) },
            ),
            matchWrap(top = 14),
        )

        rows.addView(
            settingLine(
                label = "文字区宽度（太窄会自动缩小字号）",
                min = ActionBarSettings.MIN_LABEL_WIDTH_DP,
                max = ActionBarSettings.MAX_LABEL_WIDTH_DP,
                current = actionBarSettings.labelWidthDp,
                format = { "$it dp" },
                onValue = { applyActionBarSettings(actionBarSettings.copy(labelWidthDp = it)) },
            ),
            matchWrap(top = 14),
        )

        rows.addView(
            settingLine(
                label = "按钮栏长度",
                min = ActionBarSettings.MIN_LENGTH_PERCENT,
                max = ActionBarSettings.MAX_LENGTH_PERCENT,
                current = actionBarSettings.lengthPercent,
                format = { "$it%" },
                onValue = { applyActionBarSettings(actionBarSettings.copy(lengthPercent = it)) },
            ),
            matchWrap(top = 14),
        )

        rows.addView(CheckBox(this).apply {
            text = "按钮栏横向排列（菜单在左）"
            isChecked = actionBarSettings.barHorizontal
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked ->
                applyActionBarSettings(actionBarSettings.copy(barHorizontal = checked))
            }
        }, matchWrap(top = 8))

        // ★★ 0.7.32: 「存在实体屏时默认开启虚拟屏」。
        //
        // 放在**开始界面**这一区，因为它决定的是"连上之后做什么"，而不是会话里的外观；
        // 勾选立刻存盘（它不是流参数，不进 ClientConfig，没有"重连生效"的问题）。
        rows.addView(CheckBox(this).apply {
            text = "存在实体屏时默认开启虚拟屏"
            isChecked = autoOpenVirtualDisplayEnabled
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked ->
                autoOpenVirtualDisplayEnabled = checked
                // ★ 用 load().copy(...) 而不是另存一份新对象：这个 store 里还有 FPS/码率那些
                //   字段，直接构造会把它们抹成默认值（它们由 connect() 负责保存）。
                videoSettingsStore.save(
                    videoSettingsStore.load().copy(autoOpenVirtualDisplay = checked),
                )
            }
        }, matchWrap(top = 8))
        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            text = "勾选后，仅在主机允许、存在实体屏且虚拟屏未在使用时自动请求开启并切换。"
        }, matchWrap(top = 4))

        rows.addView(CheckBox(this).apply {
            setText(R.string.auto_hdr10_title)
            isChecked = videoSettingsStore.autoHdr10
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked -> videoSettingsStore.autoHdr10 = checked }
        }, matchWrap(top = 8))
        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            setText(R.string.auto_hdr10_hint)
        }, matchWrap(top = 4))

        // ★★ 0.7.33: 远端指针 —— 自绘的虚拟光标，还是画面里的真实光标。
        //
        // 两头不能都画指针，所以这是一个**二选一**的开关，而不是"要不要多显示一个东西"。
        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            text = "远端指针"
        }, matchWrap(top = 18))
        rows.addView(CheckBox(this).apply {
            text = "显示虚拟鼠标光标"
            isChecked = showVirtualCursor
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked ->
                showVirtualCursor = checked
                videoSettingsStore.save(
                    videoSettingsStore.load().copy(showVirtualCursor = checked),
                )
                // 会话中立刻生效：本端隐藏／显示，并且告诉主机要不要把系统光标合成进画面。
                applyRemoteCursorVisibility()
                pushCursorCompositingPreference()
            }
        }, matchWrap(top = 8))
        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            // ★ 0.7.34: 这条建议**反过来了**（用户 2026-09-30 明确要求）。原来的说法是
            //   "虚拟屏当副屏时建议勾"；现在正好相反 —— 副屏时能直接看到主机的真实光标更直观，
            //   所以那个场景应该**不勾**。
            text = "勾上 = 本机自己画一个指针，位置跟着手指走。\n" +
                "★ 虚拟屏当副屏时**不建议勾** —— 不勾才能直接看到主机的真实光标，更直观。\n" +
                "不勾 = 画面里带主机的真实光标，形状与系统一致（需要主机 0.8.12 及以上）。"
        }, matchWrap(top = 4))
        rows.addView(
            settingLine(
                label = "虚拟光标大小",
                min = VideoConnectionSettings.MIN_VIRTUAL_CURSOR_PERCENT,
                max = VideoConnectionSettings.MAX_VIRTUAL_CURSOR_PERCENT,
                current = virtualCursorScalePercent,
                format = { "$it%" },
                onValue = {
                    virtualCursorScalePercent = it
                    videoSettingsStore.save(
                        videoSettingsStore.load().copy(virtualCursorScalePercent = it),
                    )
                    applyRemoteCursorSize()
                },
            ),
            matchWrap(top = 8),
        )

        // ★★ 0.7.34: 让虚拟光标**画在真实光标所在的地方**。
        //
        // 与上面那个勾是两件事：那个决定"画不画虚拟光标"，这个决定"画在哪"。
        // ★ 只在勾着虚拟光标时有意义 —— 不勾时画的本来就是画面里那个真实光标。
        rows.addView(CheckBox(this).apply {
            text = "虚拟光标跟随真实光标位置"
            isChecked = virtualCursorFollowsSystem
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked ->
                virtualCursorFollowsSystem = checked
                videoSettingsStore.save(
                    videoSettingsStore.load().copy(virtualCursorFollowsSystem = checked),
                )
            }
        }, matchWrap(top = 12))
        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            text = "勾上后，不指点时指针显示主机上真实光标的位置（需要主机上报光标状态）；" +
                "你手指一碰就切回跟手指，松手后又回到真实位置。"
        }, matchWrap(top = 4))

        rows.addView(textView(12f, Color.rgb(145, 154, 170)).apply {
            text = "性能面板"
        }, matchWrap(top = 18))
        rows.addView(
            settingLine(
                label = "字体大小（间距随之自适应）",
                min = PerformancePanelSettings.MIN_FONT_SCALE_PERCENT,
                max = PerformancePanelSettings.MAX_FONT_SCALE_PERCENT,
                current = performancePanelSettings.fontScalePercent,
                format = { "$it%" },
                onValue = {
                    applyPerformancePanelSettings(
                        performancePanelSettings.copy(fontScalePercent = it),
                    )
                },
            ),
            matchWrap(top = 8),
        )
        rows.addView(
            settingLine(
                label = "项目最小间距",
                min = PerformancePanelSettings.MIN_GAP_DP,
                max = PerformancePanelSettings.MAX_GAP_DP,
                current = performancePanelSettings.gapDp,
                format = { "$it dp" },
                onValue = {
                    applyPerformancePanelSettings(performancePanelSettings.copy(gapDp = it))
                },
            ),
            matchWrap(top = 14),
        )
        for (item in performancePanelSettings.items) {
            rows.addView(CheckBox(this).apply {
                text = item.label
                isChecked = item.enabled
                setTextColor(Color.rgb(225, 232, 240))
                setOnCheckedChangeListener { _, checked ->
                    applyPerformancePanelSettings(performancePanelSettings.with(item.key, checked))
                }
            }, matchWrap(top = 2))
        }

        return rows
    }

    /**
     * 一行设置：标签 + 当前值 + 滑块（+ 可选的「一直显示」开关）。
     *
     * 勾上 [alwaysLabel] 时滑块禁用、值显示成 [alwaysText]，并回调 [onAlways]。取消勾选时
     * **不**回调 [onAlways] —— 那时只要用滑块当前值走 [onValue] 就够，否则同一个改动会保存
     * 两次，而最终结果还取决于两条回调的先后顺序（调用方无从知道）。
     */
    private fun settingLine(
        label: String,
        min: Int,
        max: Int,
        current: Int,
        format: (Int) -> String,
        onValue: (Int) -> Unit,
        alwaysLabel: String? = null,
        always: Boolean = false,
        alwaysText: String = "一直显示",
        onAlways: () -> Unit = {},
    ): LinearLayout {
        val valueView = textView(13f, Color.WHITE)
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(
                textView(13f, Color.rgb(205, 214, 228)).apply { text = label },
                LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f),
            )
            addView(valueView)
        }
        val slider = SeekBar(this).apply {
            this.max = (max - min).coerceAtLeast(1)
            progress = (current - min).coerceIn(0, this.max)
        }
        val toggle = alwaysLabel?.let { text ->
            CheckBox(this).apply {
                this.text = text
                isChecked = always
                setTextColor(Color.rgb(205, 214, 228))
            }
        }

        fun render() {
            val on = toggle?.isChecked == true
            slider.isEnabled = !on
            slider.alpha = if (on) 0.35f else 1f
            valueView.text = if (on) alwaysText else format(min + slider.progress)
        }
        render()

        slider.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                if (fromUser) render()
            }

            override fun onStartTrackingTouch(bar: SeekBar?) = Unit

            // ★ Apply on release, not on every frame. Dragging rebuilds the whole action column's
            //   appearance dozens of times a second, and none of it is even visible from this screen
            //   (the buttons live in the remote session) — so live-applying buys nothing and costs
            //   smoothness. It also removes a class of "the app crashed while I dragged a slider"
            //   failures at the source.
            override fun onStopTrackingTouch(bar: SeekBar?) {
                onValue(min + slider.progress)
            }
        })
        toggle?.setOnCheckedChangeListener { _, checked ->
            render()
            if (checked) onAlways() else onValue(min + slider.progress)
        }

        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(
                header,
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                ),
            )
            if (toggle == null) {
                addView(slider, matchWrap())
            } else {
                addView(
                    LinearLayout(this@MainActivity).apply {
                        orientation = LinearLayout.HORIZONTAL
                        addView(
                            slider,
                            LinearLayout.LayoutParams(
                                0,
                                LinearLayout.LayoutParams.WRAP_CONTENT,
                                1f,
                            ),
                        )
                        addView(toggle)
                    },
                    matchWrap(),
                )
            }
        }
    }

    /**
     * 保存按钮栏设置并立刻应用到工具栏（不必重连）。
     *
     * ★ 整体包了兜底：入口是设置面板的滑块回调，用户拖一下滑块导致闪退是最糟的体验 ——
     *   而且会让"到底是设置没生效还是程序坏了"变得没法分辨。失败就留痕 + 继续。
     */
    private fun applyActionBarSettings(value: ActionBarSettings) {
        actionBarSettings = value
        runCatching { sessionUiSettingsStore.saveActionBar(value) }
            .onFailure { reportUiSettingFailure("保存按钮设置", it) }
        if (::remoteToolbar.isInitialized) {
            runCatching { remoteToolbar.applySettings(value) }
                .onFailure { reportUiSettingFailure("应用按钮设置", it) }
            // 朝向与"长度"决定列表该被限制在**哪个方向**上，所以要把 overlay 尺寸重算一次。
            runCatching { applyRemoteOverlaySizes() }
                .onFailure { reportUiSettingFailure("重算按钮栏尺寸", it) }
        }
    }

    /** 保存性能面板设置并立刻重画（面板可能正开着）。 */
    private fun applyPerformancePanelSettings(value: PerformancePanelSettings) {
        performancePanelSettings = value
        runCatching { sessionUiSettingsStore.savePerformancePanel(value) }
            .onFailure { reportUiSettingFailure("保存性能面板设置", it) }
        runCatching { renderPerformanceStats(lastPerformanceStats) }
            .onFailure { reportUiSettingFailure("重画性能面板", it) }
        // 勾掉「编码耗时」应当让 host **停止测量**，而不只是不显示这个数。
        syncHostTelemetrySubscription()
    }

    /**
     * 设置面板里的任何一次改动都不该让 App 崩。
     *
     * 记进诊断日志 + 一句 Toast：用户立刻知道"没生效"，我们也能从日志里拿到**真因**
     * （而不是只剩一个 tombstone）。这条是 2026-09-29 "拖到 67 以下闪退" 的直接产物。
     */
    private fun reportUiSettingFailure(what: String, error: Throwable) {
        val message = "$what 失败：${error.javaClass.simpleName}: ${error.message}"
        app.diagnosticLog.append("ui-settings", message)
        toast(message)
    }

    private fun handleBindingQr(raw: String) {
        val invite = try {
            BindInviteParser.parse(raw)
        } catch (error: IllegalArgumentException) {
            bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
            bindingStatusView.text = error.message
            return
        }
        val scope = beginNativeAuthChange()
        scanBindButton.isEnabled = false
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        bindingStatusView.text = "正在安全认领绑定…"
        bindingClient.claim(invite) { result ->
            postUi {
                if (!scope.isCurrent()) return@postUi
                result.onSuccess { (active, state) ->
                    if (active.server != scope.server) nativeSessionStore.clear()
                    bindingClient.selectServer(active.server)
                    activeBinding = active
                    renderBindingState(state)
                    scheduleBindingPoll()
                }.onFailure { error ->
                    scanBindButton.isEnabled = true
                    bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
                    bindingStatusView.text = "绑定失败：${error.message}"
                }
            }
        }
    }

    private fun scheduleBindingPoll(delayMs: Long = 1_500) {
        bindingHandler.removeCallbacks(bindingPoll)
        if (activeBinding != null && bindingForeground && !isFinishing) {
            bindingHandler.postDelayed(bindingPoll, delayMs)
        }
    }

    private val bindingPoll = object : Runnable {
        override fun run() {
            val binding = activeBinding ?: return
            bindingClient.status(binding) { result ->
                postUi {
                    if (activeBinding !== binding) return@postUi
                    result.onSuccess(::renderBindingState).onFailure { error ->
                        bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
                        bindingStatusView.text = "检查绑定状态失败：${error.message}"
                    }
                    if (activeBinding != null) scheduleBindingPoll(2_000)
                }
            }
        }
    }

    private fun renderBindingState(state: BindingState) {
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        when (state.status) {
            "claimed" -> bindingStatusView.text =
                "请在网页核对并批准：\n${state.comparisonCode ?: "核对码不可用"}"
            "approved" -> {
                beginDeviceRegistration()
            }
            "rejected" -> {
                bindingStatusView.text = "网页已拒绝本次绑定。"
                finishBindingPolling()
            }
            "expired" -> {
                bindingStatusView.text = "绑定已过期，请重新扫描。"
                finishBindingPolling()
            }
            else -> bindingStatusView.text = "等待网页确认…"
        }
    }

    private fun finishBindingPolling() {
        activeBinding = null
        bindingHandler.removeCallbacks(bindingPoll)
        scanBindButton.isEnabled = true
    }

    private fun beginDeviceRegistration() {
        val binding = activeBinding ?: return
        val scope = nativeAuthScope()
        activeBinding = null
        bindingHandler.removeCallbacks(bindingPoll)
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        bindingStatusView.text = "网页已批准，正在创建设备密钥…"
        probeExecutor.execute {
            try {
                val identity = deviceIdentityStore.getOrCreate()
                bindingClient.registrationOptions(binding) { result ->
                    result.onSuccess { challenge ->
                        try {
                            val message = AndroidDeviceProtocol.registrationMessage(
                                challenge.ceremonyId,
                                challenge.challenge,
                                binding.bindingId,
                                identity.deviceId,
                                identity.publicKey,
                            )
                            val signature = deviceIdentityStore.sign(message)
                            postUi { if (scope.isCurrent()) bindingStatusView.text = "正在验证设备密钥…" }
                            bindingClient.verifyRegistration(
                                binding,
                                challenge.ceremonyId,
                                identity.deviceId,
                                identity.publicKey,
                                signature,
                            ) { verification ->
                                postUi {
                                    if (!scope.isCurrent()) return@postUi
                                    verification.onSuccess { tokens ->
                                        invalidateNativeAuth()
                                        nativeSessionStore.save(tokens)
                                        renderDeviceKeyAvailability(true)
                                        bindingStatusView.setTextColor(Color.rgb(90, 225, 175))
                                        bindingStatusView.text = "本机已安全绑定到账号。"
                                        loadHosts()
                                    }.onFailure(::showBindingFailure)
                                    scanBindButton.isEnabled = true
                                }
                            }
                        } catch (error: Exception) {
                            postUi {
                                if (!scope.isCurrent()) return@postUi
                                showBindingFailure(error)
                                scanBindButton.isEnabled = true
                            }
                        }
                    }.onFailure { error ->
                        postUi {
                            if (!scope.isCurrent()) return@postUi
                            showBindingFailure(error)
                            scanBindButton.isEnabled = true
                        }
                    }
                }
            } catch (error: Exception) {
                postUi {
                    if (!scope.isCurrent()) return@postUi
                    showBindingFailure(error)
                    scanBindButton.isEnabled = true
                }
            }
        }
    }

    private fun renderDeviceKeyAvailability(hasDeviceKey: Boolean) {
        bindingHintView.visibility = if (hasDeviceKey) View.GONE else View.VISIBLE
        deviceLoginButton.visibility = if (hasDeviceKey) View.VISIBLE else View.GONE
    }

    private fun loginWithDeviceKey() {
        val scope = beginNativeAuthChange()
        deviceLoginButton.isEnabled = false
        bindingStatusView.setTextColor(Color.rgb(205, 214, 228))
        bindingStatusView.text = "正在验证本机身份…"
        probeExecutor.execute {
            val identity = deviceIdentityStore.current()
            if (identity == null) {
                postUi {
                    if (!scope.isCurrent()) return@postUi
                    renderDeviceKeyAvailability(false)
                    showBindingFailure(IllegalStateException("本机尚未绑定，请先扫描网页二维码"))
                    deviceLoginButton.isEnabled = true
                }
                return@execute
            }
            bindingClient.loginOptions(identity.deviceId, scope.server) { result ->
                result.onSuccess { challenge ->
                    try {
                        val signature = deviceIdentityStore.sign(
                            AndroidDeviceProtocol.loginMessage(
                                challenge.ceremonyId, challenge.challenge, identity.deviceId,
                            ),
                        )
                        bindingClient.verifyLogin(
                            challenge.ceremonyId, identity.deviceId, signature, scope.server,
                        ) { verification ->
                            postUi {
                                if (!scope.isCurrent()) return@postUi
                                verification.onSuccess { tokens ->
                                    invalidateNativeAuth()
                                    nativeSessionStore.save(tokens)
                                    bindingStatusView.setTextColor(Color.rgb(90, 225, 175))
                                    bindingStatusView.text = "本机密钥登录成功。"
                                    loadHosts()
                                }.onFailure(::showBindingFailure)
                                deviceLoginButton.isEnabled = true
                            }
                        }
                    } catch (error: Exception) {
                        postUi {
                            if (!scope.isCurrent()) return@postUi
                            showBindingFailure(error)
                            deviceLoginButton.isEnabled = true
                        }
                    }
                }.onFailure { error ->
                    postUi {
                        if (!scope.isCurrent()) return@postUi
                        showBindingFailure(error)
                        deviceLoginButton.isEnabled = true
                    }
                }
            }
        }
    }

    private fun showBindingFailure(error: Throwable) {
        bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
        bindingStatusView.text = "账号验证失败：${error.message ?: error.javaClass.simpleName}"
    }

    private fun restoreNativeSession() {
        val refreshToken = nativeSessionStore.refreshToken() ?: return
        val scope = nativeAuthScope()
        deviceLoginButton.isEnabled = false
        bindingStatusView.text = "正在恢复 Android 登录…"
        bindingClient.refresh(refreshToken, scope.server) { result ->
            postUi {
                if (!scope.isCurrent()) return@postUi
                result.onSuccess { grant ->
                    nativeSessionStore.updateAccess(grant.accessToken, grant.expiresIn)
                    bindingStatusView.setTextColor(Color.rgb(90, 225, 175))
                    bindingStatusView.text = "Android 登录已恢复。"
                    loadHosts()
                }.onFailure {
                    nativeSessionStore.clear()
                    showBindingFailure(it)
                }
                deviceLoginButton.isEnabled = true
            }
        }
    }

    private inner class NativeAuthScope(val epoch: Long, val server: okhttp3.HttpUrl) {
        fun isCurrent(): Boolean = epoch == nativeAuthEpoch && server == bindingClient.server
    }

    private fun nativeAuthScope() = NativeAuthScope(nativeAuthEpoch, bindingClient.server)

    private fun invalidateNativeAuth(cancelInvites: Boolean = true) {
        ++nativeAuthEpoch
        ++hostListEpoch
        hostRows = emptyList()
        hostListView.removeAllViews()
        if (takeoverConfirmation != null || takeoverCall != null) {
            toast("登录状态已变化，请重新选择电脑连接。")
        }
        if (cancelInvites) cancelPendingResumeRetries() else cancelManagedTakeover()
    }

    private fun beginNativeAuthChange(): NativeAuthScope {
        invalidateNativeAuth()
        finishBindingPolling()
        deviceLoginButton.isEnabled = true
        return nativeAuthScope()
    }

    /**
     * 取一个可用的 access token，必要时先刷新。
     *
     * [onFailure] 让调用方能自己决定"拿不到 token"该怎么办。**自动恢复一定要传它** ——
     * 默认的 [showBindingFailure] 是把错误写到 `controlPanel` 上，而远程会话里那个面板是
     * `GONE`（铁律 58）⇒ 用户会卡在一块黑屏上，什么也看不到。
     */
    private fun withAccess(
        scope: NativeAuthScope = nativeAuthScope(),
        forceRefresh: Boolean = false,
        onFailure: (Throwable) -> Unit = ::showBindingFailure,
        action: (String) -> Unit,
    ) {
        if (!scope.isCurrent()) return
        val current = nativeSessionStore.accessToken
        if (!forceRefresh && current != null && nativeSessionStore.accessExpiresAt > System.currentTimeMillis() + 30_000) {
            action(current)
            return
        }
        val refreshToken = nativeSessionStore.refreshToken()
        if (refreshToken == null) {
            onFailure(IllegalStateException("请先使用本机密钥登录"))
            return
        }
        bindingClient.refresh(refreshToken, scope.server) { result ->
            postUi {
                if (!scope.isCurrent()) return@postUi
                result.onSuccess { grant ->
                    nativeSessionStore.updateAccess(grant.accessToken, grant.expiresIn)
                    action(grant.accessToken)
                }.onFailure {
                    val latest = nativeSessionStore.accessToken
                    if (latest != null && latest != current &&
                        nativeSessionStore.accessExpiresAt > System.currentTimeMillis() + 30_000
                    ) {
                        action(latest)
                        return@onFailure
                    }
                    nativeSessionStore.clear()
                    onFailure(it)
                    invalidateNativeAuth(cancelInvites = false)
                }
            }
        }
    }

    private fun loadHosts() {
        val scope = nativeAuthScope()
        val epoch = ++hostListEpoch
        hostRows = emptyList()
        hostListView.removeAllViews()
        hostListView.addView(textView(13f, Color.rgb(145, 154, 170)).apply {
            text = "正在载入电脑…"
        })
        fun failed(error: Throwable) {
            if (scope.isCurrent() && epoch == hostListEpoch) {
                hostListView.removeAllViews()
                showBindingFailure(error)
            }
        }
        withAccess(scope, onFailure = ::failed) { accessToken ->
            if (epoch != hostListEpoch) return@withAccess
            bindingClient.hosts(accessToken, scope.server) { result ->
                postUi {
                    if (!scope.isCurrent() || epoch != hostListEpoch) return@postUi
                    result.onSuccess { hosts ->
                        hostRows = hosts
                        renderHosts(scope, epoch)
                    }.onFailure(::failed)
                }
            }
        }
    }

    private fun renderHosts(scope: NativeAuthScope, epoch: Long) {
        hostListView.removeAllViews()
        if (hostRows.isEmpty()) {
            hostListView.addView(textView(13f, Color.rgb(145, 154, 170)).apply {
                text = "这个账号还没有电脑。在电脑浏览器登录同一信令站点、同一账号，点「添加 Host」" +
                    "填写电脑上的配对码（每台电脑配对一次），再回手机点「刷新」。"
            })
        }
        hostRows.forEach { host ->
            val label = if (host.online) "● ${host.name}  ·  ${host.policy.action}" else "○ ${host.name}"
            hostListView.addView(secondaryButton(label).apply {
                isEnabled = host.online && session == null
                setOnClickListener {
                    if (scope.isCurrent() && epoch == hostListEpoch) {
                        withAudioChoice { connectManagedHost(host, it) }
                    }
                }
            }, matchWrap(top = 4))
            if (host.policy != HostConnectionPolicy.UNKNOWN) {
                hostListView.addView(textView(13f, Color.rgb(164, 182, 199)).apply {
                    text = "连接策略：${host.policy.label}"
                }, matchWrap(top = 2))
            }
        }
    }

    /**
     * 取一份新邀请（必要时退避重试），拿到后交给 [onInvite]。
     *
     * ★★ 两条路共用：**用户手动点连接** 与 **回前台自动恢复**。
     *
     * 只有手动首请求能申请接管。普通占用仍按原计划重试，用户可随时重新点选电脑。
     * 仅自动恢复在收到明确冲突后加快探测。
     * 那个占用标记要等**服务端察觉上一个客户端已经走了**才释放（客户端不干净地消失时，
     * 靠心跳发现，约 30–60 秒），所以"试一次就放弃"必然踩在这个窗口里。
     *
     * ★ 这个缺口原先只在一半上堵了：我最初的重试**只加在自动恢复那条路上**，
     *   手动点连接那条一动不动 —— 于是"手动点一下没好"就真的是没好了。
     *
     * ★ [tag] 用于日志与 Toast 区分来源（"手动连接" / "自动恢复"）。
     */
    private fun requestInviteWithRetry(
        hostId: String,
        attempt: Int,
        tag: String,
        manualHost: HostSummary? = null,
        retry: InviteRetryWindow = InviteRetryWindow(automatic = tag == TAG_RESUME),
        onInvite: (String) -> Unit,
    ) {
        if (manualHost == null && (takeoverDialog != null || takeoverCall != null)) return
        val generation = resumeRetryGeneration.get()
        val scope = nativeAuthScope()
        val confirmationEpoch = takeoverUiEpoch
        val reconnect = managedHostReconnect(automatic = manualHost == null, attempt = attempt)
        if (!reconnect) manualInvitePending = true
        app.diagnosticLog.append(
            "lifecycle",
            "$tag: requesting a fresh invite ($attempt), reconnect=$reconnect, policy=${manualHost?.policy}",
        )
        withAccess(
            scope = scope,
            onFailure = { error ->
                if (resumeRetryGeneration.get() != generation) {
                    app.diagnosticLog.append("lifecycle", "$tag: stale token failure ignored")
                    return@withAccess
                }
                if (!reconnect) manualInvitePending = false
                onInviteUnavailable(scope, hostId, attempt, tag, onInvite, error, retry)
            },
        ) { accessToken ->
            if (resumeRetryGeneration.get() != generation) return@withAccess
            bindingClient.connectHost(
                hostId, accessToken,
                reconnect = reconnect,
                targetServer = scope.server,
            ) { result ->
                postUi {
                    // ★★ 这个守卫是 2026-09-29 补的，补的是一个**真的会伤人**的窗口：
                    //   HTTP 请求在飞的时候用户可能点了「断开」（或退出账号），那一刻
                    //   `cancelPendingResumeRetries()` 会把代数 +1、把在等的 postDelayed 作废 ——
                    //   但**已经在飞的这一次回调没有人拦**。于是它拿到邀请之后照样
                    //   `startSession`，用户就会看到"明明断开了，连接又自己冒出来"。
                    //   ⇒ 成功路径也必须核对代数，和 postDelayed 里那条守卫对称。
                    if (!scope.isCurrent() || resumeRetryGeneration.get() != generation) {
                        (result.getOrNull() as? ManagedHostConnectResult.Confirmation)?.discard()
                        app.diagnosticLog.append(
                            "lifecycle",
                            "$tag: invite arrived after the request was cancelled; dropped",
                        )
                        return@postUi
                    }
                    if (manualHost == null && (takeoverDialog != null || takeoverCall != null)) return@postUi
                    if (!reconnect) manualInvitePending = false
                    result.onSuccess { response ->
                        when (response) {
                            is ManagedHostConnectResult.Invite -> {
                                app.diagnosticLog.append("lifecycle", "$tag: fresh invite obtained")
                                onInvite(response.value)
                            }
                            is ManagedHostConnectResult.Confirmation -> {
                                if (manualHost != null && !reconnect) {
                                    app.diagnosticLog.append("lifecycle", "connect: confirmation offered")
                                    showManagedTakeover(manualHost, scope, generation, confirmationEpoch, response, onInvite)
                                } else {
                                    response.discard()
                                }
                            }
                        }
                    }.onFailure { error ->
                        onInviteUnavailable(scope, hostId, attempt, tag, onInvite, error, retry)
                    }
                }
            }
        }
    }

    private fun showManagedTakeover(
        host: HostSummary,
        scope: NativeAuthScope,
        generation: Int,
        confirmationEpoch: Long,
        confirmation: ManagedHostConnectResult.Confirmation,
        onInvite: (String) -> Unit,
    ) {
        fun isCurrent() = scope.isCurrent() && generation == resumeRetryGeneration.get() &&
            confirmationEpoch == takeoverUiEpoch && appInForeground && !isFinishing && !isDestroyed &&
            session == null && !connectionPreparing

        if (!isCurrent() || takeoverDialog != null || takeoverCall != null) {
            confirmation.discard()
            if (scope.isCurrent()) showTakeoverRetry()
            return
        }

        var explicitlyConfirmed = false
        val dialog = AlertDialog.Builder(this)
            .setTitle("确认接管连接")
            .setMessage("「${host.name}」正在使用。继续将断开这台电脑上的旧连接，是否接管？")
            .setNegativeButton("取消", null)
            .setPositiveButton("确认接管") { clicked, _ ->
                explicitlyConfirmed = true
                if (takeoverCall != null) return@setPositiveButton
                if (takeoverDialog !== clicked || takeoverConfirmation !== confirmation || !isCurrent()) {
                    confirmation.discard()
                    if (scope.isCurrent()) showTakeoverRetry()
                    return@setPositiveButton
                }
                // Pin the original login/server and consume before enqueue. A 401/409 never refreshes or resubmits.
                val request = confirmation.consumeRequest()
                if (request == null) {
                    showTakeoverRetry()
                    return@setPositiveButton
                }
                bindingStatusView.text = "正在接管连接…"
                takeoverCall = bindingClient.confirmHostTakeover(request) { result ->
                    postUi {
                        if (confirmationEpoch != takeoverUiEpoch) return@postUi
                        takeoverCall = null
                        if (!isCurrent()) {
                            if (scope.isCurrent()) showTakeoverRetry()
                            return@postUi
                        }
                        val invite = result.getOrNull()?.takeIf { runCatching { InviteParser.parse(it) }.isSuccess }
                        if (invite != null) onInvite(invite) else showTakeoverRetry()
                    }
                }
            }
            .create()
        takeoverDialog = dialog
        takeoverConfirmation = confirmation
        dialog.setOnDismissListener {
            confirmation.discard()
            if (takeoverDialog === dialog) {
                takeoverDialog = null
                takeoverConfirmation = null
                if (!explicitlyConfirmed && isCurrent()) bindingStatusView.text = "已取消接管。"
            }
        }
        dialog.show()
    }

    private fun showTakeoverRetry() {
        bindingStatusView.setTextColor(Color.rgb(255, 130, 130))
        bindingStatusView.text = "未能接管连接，请重新选择电脑并重试。"
    }

    private fun cancelManagedTakeover() {
        ++takeoverUiEpoch
        takeoverConfirmation?.discard()
        takeoverConfirmation = null
        val dialog = takeoverDialog
        takeoverDialog = null
        dialog?.dismiss()
        takeoverCall?.cancel()
        takeoverCall = null
    }

    /**
     * 拿不到新邀请（多半是"主机仍被占用"，也可能只是网络没醒）⇒ **隔一会儿再试**，试完才放弃。
     *
     * 短探测结束后仍保留原本的长退避预算。
     * ★ 与"会话失败"的重试预算**分开**：那是"连上了又断"，这是"还没连上"，节奏不同。
     */
    private fun onInviteUnavailable(
        scope: NativeAuthScope,
        hostId: String,
        attempt: Int,
        tag: String,
        onInvite: (String) -> Unit,
        error: Throwable,
        retry: InviteRetryWindow,
    ) {
        val message = error.message ?: error.javaClass.simpleName
        app.diagnosticLog.append(
            "lifecycle",
            "$tag: invite unavailable ($attempt): $message",
        )
        val stillWanted = if (tag == TAG_RESUME) userWantsConnected && lastConnection != null else true
        val delay = if (stillWanted) retry.delayMs(attempt, error) else null
        if (delay != null) {
            val generation = resumeRetryGeneration.get()
            app.diagnosticLog.append("lifecycle", "$tag: retrying in ${delay}ms")
            if (attempt == 1) {
                // 远程会话里 `showStatus` 挂在 GONE 的 `controlPanel` 上（铁律 58）；只有 Toast 一定看得见。
                toast(
                    if (tag == TAG_MANUAL && error is HostInviteConflict && error.occupied) {
                        "电脑正在使用，将继续重试。可重新点选电脑申请连接。".also { bindingStatusView.text = it }
                    } else if (message.contains("already in use", ignoreCase = true)) {
                        "主机仍被上一次会话占用，正在等待释放…"
                    } else {
                        "暂时拿不到连接，正在重试…"
                    },
                )
            }
            bindingHandler.postDelayed(
                {
                    if (scope.isCurrent() && resumeRetryGeneration.get() == generation) {
                        requestInviteWithRetry(hostId, attempt + 1, tag, retry = retry, onInvite = onInvite)
                    } else {
                        app.diagnosticLog.append("lifecycle", "$tag: retry cancelled")
                    }
                },
                delay,
            )
            return
        }
        toast("拿不到连接，请稍后再点「连接」")
        if (tag == TAG_RESUME) {
            finishFailedSession("恢复失败（已试 $attempt 次）：$message")
        } else {
            showBindingFailure(IllegalStateException("连接失败（已试 $attempt 次）：$message"))
        }
    }

    private fun connectManagedHost(host: HostSummary, audioBitrateKbps: Int?) {
        if (session != null || connectionPreparing || takeoverCall != null || takeoverDialog != null) return
        if (manualInvitePending) return toast("正在申请连接，请稍候…")
        cancelPendingResumeRetries()
        bindingStatusView.text = "正在请求 Host 连接…"
        requestInviteWithRetry(host.id, attempt = 1, tag = TAG_MANUAL, manualHost = host) { managedInvite ->
            inviteInput.setText(managedInvite)
            // hostId 一路传下去：会话若被后台掐断，恢复时要靠它**重新申请**一份新邀请。
            connect(host.id, audioBitrateKbps)
        }
    }

    private fun logoutNativeSession() {
        val refreshToken = nativeSessionStore.refreshToken()
        val scope = beginNativeAuthChange()
        nativeSessionStore.clear()
        if (refreshToken == null) {
            bindingStatusView.text = "当前没有 Android 登录。"
            return
        }
        bindingClient.logout(refreshToken, scope.server) { result ->
            postUi {
                if (!scope.isCurrent()) return@postUi
                if (result.isSuccess) {
                    bindingStatusView.text = "已退出 Android 账号。"
                } else {
                    bindingStatusView.text = "本地登录已清除；服务端撤销将在会话过期后生效。"
                }
            }
        }
    }

    private fun updateSoundButton() {
        val playing = session?.audioPlaying == true
        soundButton.active = playing
        soundButton.setIcon(if (playing) RemoteActionIcon.SOUND else RemoteActionIcon.MUTED)
        soundButton.contentDescription = if (playing) "声音已开启，点按静音" else "声音已关闭，点按开启"
    }

    private fun toggleRemoteSound() {
        val active = session ?: return toast("正在连接，请稍后再试")
        val request = lastConnection ?: return
        if (connectionPreparing || active.isClosed || active.wasReplaced) return
        if (request.audioBitrateKbps == null) {
            if (request.hostId == null) {
                infoDialog("声音", "请在连接前勾选「接收电脑声音」，再使用新邀请连接。")
                return
            }
            val bitrate = enteredAudioBitrate() ?: OpusSdp.DEFAULT_BITRATE_KBPS
            AlertDialog.Builder(this)
                .setTitle("开启电脑声音")
                .setMessage("本次连接没有请求音频。开启后将短暂重连，不改变下次手动连接的设置。")
                .setNegativeButton("取消", null)
                .setPositiveButton("开启并重连") { _, _ ->
                    if (session === active && lastConnection === request && userWantsConnected &&
                        !active.wasReplaced && !active.isClosed && appInForeground &&
                        takeoverDialog == null && takeoverCall == null) {
                        lastConnection = request.copy(audioBitrateKbps = bitrate, muted = false)
                        resumeConnectionNow("开启电脑声音")
                    }
                }.show()
            return
        }
        if (!active.audioAvailable) {
            toast(if (firstFrameDrawn.get()) "本次连接没有可用音轨，请检查主机声音设置" else "正在连接音频…")
            return
        }
        val play = !active.audioPlaying
        if (!active.setPlaybackEnabled(play)) return toast("声音切换失败，请重试")
        lastConnection = request.copy(muted = !play)
        updateSoundButton()
        toast(if (play) "电脑声音已开启" else "电脑声音已静音")
    }

    private fun enteredAudioBitrate(): Int? =
        audioBitrateInput.text.toString().toIntOrNull()?.takeIf(OpusSdp::isValidBitrateKbps)

    private fun withAudioChoice(start: (Int?) -> Unit) {
        if (!receiveAudio.isChecked) return start(null)
        val bitrate = enteredAudioBitrate() ?: return showStatus("Opus 码率必须为 6–510 kbps 的整数", true)
        start(bitrate)
    }

    private fun connect(hostId: String? = null, audioBitrateKbps: Int?) {
        if (takeoverCall != null) return
        // ★ 这两条 return 原先什么都不写，于是"点了没反应"这件事在日志里完全不存在 ——
        //   用户报的正是"点连接毫无反应"，而我只能靠猜（铁律 5：要能区分"没生效"和"没执行"）。
        if (session != null) {
            app.diagnosticLog.append("lifecycle", "connect ignored: a session is already present")
            return
        }
        if (connectionPreparing) {
            app.diagnosticLog.append(
                "lifecycle",
                "connect ignored: still preparing the previous attempt " +
                    "(watchdog will recover it in ≤${PREPARATION_WATCHDOG_MS}ms)",
            )
            toast("上一个连接还在准备中，请稍候…")
            return
        }
        val invite = try {
            InviteParser.parse(inviteInput.text.toString())
        } catch (error: IllegalArgumentException) {
            return showStatus(error.message ?: "邀请无效", true)
        }
        val fps = fpsInput.text.toString().toIntOrNull()
        val bitrateMbps = bitrateInput.text.toString().toIntOrNull()
        val scale = scaleInput.text.toString().toIntOrNull()
        val quality = qualityInput.text.toString().toIntOrNull()
        if (fps !in 1..240 || bitrateMbps !in 1..1000 || scale !in 10..100 ||
            quality !in 1..51
        ) {
            return showStatus("FPS/码率/缩放/质量参数无效", true)
        }
        val videoSettings = VideoConnectionSettings(
            fps = fps!!,
            bitrateMbps = bitrateMbps!!,
            scalePercent = scale!!,
            rateControl = selectedRateControl,
            quality = quality!!,
            audioBitrateKbps = audioBitrateKbps ?: enteredAudioBitrate() ?: videoSettingsStore.load().audioBitrateKbps,
            // ★★ 0.7.32: 这个构造点**只读 UI 控件**，所以"不是输入框"的设置必须在这里
            //   显式带上 —— 漏了它，用户勾过的选项会在每次点连接时被静默改回默认值。
            //   （同族的坑这个项目踩过 8 次，见铁律 115。）
            autoOpenVirtualDisplay = autoOpenVirtualDisplayEnabled,
            showVirtualCursor = showVirtualCursor,
            virtualCursorScalePercent = virtualCursorScalePercent,
            virtualCursorFollowsSystem = virtualCursorFollowsSystem,
        )
        val config = videoSettings.toClientConfig()
        videoSettingsStore.save(videoSettings)
        diagnosticsView.text = "log: ${app.diagnosticLog.path()}"
        userWantsConnected = true
        resumePending = false
        // 用户主动发起的连接拿满重试额度；否则上一次自动恢复用剩的计数会立刻把这次也判成"超限"。
        autoResumeAttempts.set(0)
        // 手动连接优先于任何在飞的自动恢复重试。
        cancelPendingResumeRetries()
        // ★ 用户手动点连接时**也**重建运行时。
        //   理由是真机反馈："黑屏之后手动断开重连**也还是黑**" —— 手动重连走的是本函数，
        //   不经过 resumeConnectionNow，于是它拿到的仍是那套可能已经坏掉的共享 EGL context。
        //   用户主动点一次连接不值钱，换来"每次都是干净管线"。
        resetRuntimeBeforeNextSession = true
        // ★ 记下参数：会话被后台掐断后要用**同一份**重连，而不是让用户回来重填一遍。
        lastConnection = ConnectionRequest(hostId, invite, config, audioBitrateKbps)
        enterRemoteMode()
        // Reconnect uses the active session’s choice; new sessions read the saved checkbox.
        startSession(invite, config, audioBitrateKbps)
    }

    /**
     * 用给定参数真正建立会话。
     *
     * 与 [connect] 分开，是因为"用户新发起一次连接"和"回前台恢复被掐断的连接"只有两处不同：
     * 前者要重新读输入框、重新进入远程模式，后者两样都跳过。**建立会话这一段必须完全一致** ——
     * 否则自动恢复会走一条和手动连接不同的路径，而那条路径平时没人会去测。
     */
    private fun startSession(invite: ConnectionInvite, config: ClientConfig, audioBitrateKbps: Int? = null) {
        val preferHdr10 = videoSettingsStore.autoHdr10
        updateSoundButton()
        // ★ 新会话从"还没收到过帧"开始。留着上一会话的时间戳，它会在第一帧到达之前就被
        //   `onStart` 判成"好久没帧了"，于是刚回来又重连一次 —— 变成来回重连。
        lastFrameAtMs.set(0)
        // 记录这次会话从何时开始 —— "从未收到帧"的判据需要它（见字段注释）。
        sessionStartedAtMs.set(SystemClock.elapsedRealtime())
        // 旧的布防一律撤销；真正的布防在收到 StreamHeader 之后（见 onStreamHeader）——
        // 那里才代表"媒体链路已经就绪"，用它当起点才不会把"网络慢、连得久"误判成"起不来"。
        bindingHandler.removeCallbacks(firstFrameWatchdog)
        connectButton.isEnabled = false
        disconnectButton.isEnabled = true
        codecProbeButton.isEnabled = false
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        connectionPreparing = true
        showStatus("正在准备 WebRTC 解码器…")
        // ★ 兜底：这一步要重建运行时（可能碰到原生线程握手），卡住就没有任何东西能发现它。
        //   布防在置位之后、任务提交之前，两者之间不留空隙（铁律：不产生错误的故障只能靠看门狗）。
        watchdogHandler.removeCallbacks(preparationWatchdog)
        // ★★★ 0.7.35：布防在**独立线程**的 watchdogHandler 上（原来是主线程 —— 而它要救的
        //   就是主线程被堵死的情况，见 watchdogThread 的注释）。
        watchdogHandler.postDelayed(preparationWatchdog, PREPARATION_WATCHDOG_MS)
        probeExecutor.execute {
            // ★ 在**取运行时之前**重建它：顺序反了就等于白重建（拿到的还是旧的那套）。
            // ★★ 0.7.35：`skipRuntimeRebuildOnce` 是一次性的"让路"——
            //   若上一次准备正是卡在重建运行时上（由看门狗置位），这一次就跳过重建、
            //   直接建会话。少了这一条，恢复路径会永远卡在同一处。
            if (resetRuntimeBeforeNextSession && !skipRuntimeRebuildOnce) {
                resetRuntimeBeforeNextSession = false
                rebuildRuntimeAfterFailure()
            }
            skipRuntimeRebuildOnce = false
            val runtime = runCatching { app.rtcRuntime }
            postUi {
                if (!connectionPreparing) return@postUi
                runtime.onSuccess { readyRuntime ->
                    try {
                        val readyRenderer = ensureRemoteRenderer(readyRuntime, preferHdr10)
                        val hdrLayer = hdr10VideoLayer
                        val readyDisplays = SessionDisplays()
                        val readySession = RtcSession(
                            runtime = readyRuntime,
                            httpClient = app.httpClient,
                            invite = invite,
                            clientConfig = config,
                            diagnostics = app.diagnosticLog,
                            observer = geometryObserver(readyRenderer, readyDisplays),
                            // What the picker saved, if anything. Defaults to "everything I can
                            // decode", which the Host then narrows to the best of the intersection.
                            codecMask = videoSettingsStore.loadCodecMask(),
                            receiveAudio = audioBitrateKbps != null,
                            audioBitrateKbps = audioBitrateKbps ?: OpusSdp.DEFAULT_BITRATE_KBPS,
                            initiallyMuted = lastConnection?.muted == true,
                            weakNetwork = videoSettingsStore.weakNetwork,
                            dynamicResolution = videoSettingsStore.dynamicResolution,
                            foregroundWifi = { appInForeground && routes?.wifi == true },
                            preferHdr10 = hdrLayer != null,
                        )
                        session = readySession
                        replacementOwner.bind(readySession.replacementKey)
                        routes?.newSession()
                        displays = readyDisplays
                        hdrLayer?.bind { surface, display ->
                            if (session === readySession && hdr10VideoLayer === hdrLayer) {
                                readySession.setHdr10Surface(surface, display)
                            }
                        }
                        connectionPreparing = false
                        // 准备阶段结束了 —— 撤掉兜底看门狗（后面交给 firstFrameWatchdog）。
                        watchdogHandler.removeCallbacks(preparationWatchdog)
                        RemoteSessionService.start(this)
                        readySession.connect()
                    } catch (error: Throwable) {
                        failConnectionPreparation(error)
                    }
                }.onFailure(::failConnectionPreparation)
            }
        }
    }

    private fun disconnect(reason: String) {
        // 用户主动断开 ⇒ 关掉所有自动恢复。少了这一条，用户断开后随便切一次后台再回来，
        // 连接会自己冒出来。
        userWantsConnected = false
        resumePending = false
        lastConnection = null
        connectionPreparing = false
        autoResumeAttempts.set(0)
        bindingHandler.removeCallbacks(suspendWhenBackgrounded)
        bindingHandler.removeCallbacks(firstFrameWatchdog)
        watchdogHandler.removeCallbacks(preparationWatchdog)
        cancelPendingResumeRetries()
        releaseSessionKeyboard()
        touchController?.cancel()
        detachRemoteTrack()
        setPerformanceStatsVisible(false)
        val dying = session
        session = null
        closeSessionOffMainThread(dying, reason)
        RemoteSessionService.stop(this)
        connectButton.isEnabled = true
        disconnectButton.isEnabled = false
        codecProbeButton.isEnabled = true
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        releaseRemoteRenderer()
        leaveRemoteMode()
    }

    private fun runCodecProbe() {
        if (session != null || connectionPreparing) return
        codecProbeButton.isEnabled = false
        diagnosticsView.text = getString(R.string.codec_probe_running)
        probeExecutor.execute {
            val report = RtcCodecProbe(app.rtcRuntime).run()
            runOnUiThread {
                if (!isDestroyed) {
                    diagnosticsView.text = report
                    codecProbeButton.isEnabled = true
                }
            }
        }
    }

    private fun ensureRemoteRenderer(runtime: RtcRuntime, preferHdr10: Boolean): TextureViewVideoRenderer {
        renderer?.let { return it }
        // 新渲染器 ⇒ "画出来了"这件事要重新证明一次。
        firstFrameDrawn.set(false)
        val readyRenderer = TextureViewVideoRenderer(this)
        readyRenderer.init(runtime.eglBase.eglBaseContext, object : RendererCommon.RendererEvents {
            override fun onFirstFrameRendered() = forRenderer(readyRenderer) {
                this@MainActivity.onFirstFrameRendered()
                hdr10VideoLayer?.onSdrFrameDrawn()
            }

            override fun onFrameResolutionChanged(width: Int, height: Int, rotation: Int) =
                forRenderer(readyRenderer) {
                    this@MainActivity.onFrameResolutionChanged(width, height, rotation)
                }
        })
        readyRenderer.setMirror(false)
        // Surface 生命周期写进诊断日志，便于区分未出帧和表面异常。
        readyRenderer.onSurfaceEvent = { event -> app.diagnosticLog.append("renderer", event) }
        renderer = readyRenderer
        // Preserve the original TextureView hierarchy with HDR off. When opted in, both surfaces
        // and the input mapping share the same viewport slot, including fractional zoom/pan.
        hdr10VideoLayer = if (preferHdr10 && remoteVideoLayer.isHardwareAccelerated &&
            Hdr10Support.hasHdrDisplay(remoteVideoLayer.display)
        ) {
            try {
                Hdr10VideoLayer(this, readyRenderer)
            } catch (error: RuntimeException) {
                app.diagnosticLog.append("renderer", "HDR10 layer unavailable: ${error.javaClass.simpleName}")
                null
            }
        } else null
        val videoSlot = hdr10VideoLayer ?: readyRenderer
        // The picture lives inside the rotating video layer, and the touch surface sits above it.
        // Both are laid out by RemoteViewportController so they stay in step at every rotation.
        remoteVideoLayer.addView(videoSlot, FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT,
            Gravity.CENTER,
        ))
        touchController = RemoteTouchController(
            view = remoteTouchLayer,
            contentView = videoSlot,
            onDirectViewportChanged = ::reflectRemotePointerAfterRelayout,
            send = ::sendRemoteInput,
            onPointerMoved = { x, y -> onLocalPointerMoved(x, y) },
            onRemotePointer = { x, y -> lastRemotePointer = x to y },
            rootSizeProvider = { remoteRoot.width to remoteRoot.height },
            initialScrollScale = gestureSettingsStore.load().scrollScale,
            trace = { app.diagnosticLog.append("gesture", it) },
            // ★ 用户要求：手指一旦落到远程画面上，按钮文字立刻缩回纯图标，不再挡着画面。
            onTouchDown = { remoteToolbar.collapseLabelsNow() },
        ).apply {
            viewport.edgePaddingPx = DIRECT_TOUCH_EDGE_PADDING_DP * resources.displayMetrics.density
            // Panning is free (the user asked to be able to park the desktop anywhere, black bars and
            // all), so this is only the sliver that must stay reachable: below it the picture could not
            // be dragged back. Scaled by density so it feels the same on any screen.
            viewport.keepVisiblePx = KEEP_VISIBLE_DP * resources.displayMetrics.density
            // Bound the initial layout even if a saved 12x zoom is restored before decoding.
            if (hdr10VideoLayer != null) viewport.setVideoBufferSize(remoteRoot.width, remoteRoot.height)
            viewport.setRootSize(remoteRoot.width, remoteRoot.height)
        }
        remoteKeySender = RemoteKeySender(::sendRemoteInput)
        if (directInputMode) applyDirectInputMode(true)
        remoteRoot.post { refreshRemoteViewport() }
        return readyRenderer
    }

    private fun forRenderer(owner: TextureViewVideoRenderer, action: () -> Unit) = postUi {
        if (renderer === owner) action()
    }

    private fun geometryObserver(
        owner: TextureViewVideoRenderer,
        connection: SessionDisplays,
    ): RtcSession.Observer =
        object : RtcSession.Observer by this {
            // A retry can reuse a renderer. Check the connection on the UI thread, not at post time.
            private fun whileCurrent(action: () -> Unit) = postUi {
                if (displays === connection && session != null) action()
            }

            override fun onDisplayModes(modes: DisplayModes) = whileCurrent {
                this@MainActivity.onDisplayModes(modes)
            }

            override fun onDisplayTargets(targets: DisplayTargets) = whileCurrent {
                this@MainActivity.onDisplayTargets(targets)
            }

            override fun onCodecSupport(support: CodecSupport) = whileCurrent {
                this@MainActivity.onCodecSupport(support)
            }

            override fun onClipboardHistory(history: ClipboardHistory) = whileCurrent {
                this@MainActivity.onClipboardHistory(history)
            }

            override fun onClipboardChanged() = whileCurrent { clipboardPanel.onClipboardChanged() }

            override fun onHdr10Active(active: Boolean) = whileCurrent {
                if (renderer === owner) hdr10VideoLayer?.setHdrActive(active)
            }

            override fun onVideoTrack(track: VideoTrack) = forRenderer(owner) {
                this@MainActivity.onVideoTrack(track)
            }

            override fun onStreamHeader(header: StreamHeader, desktopIndependent: Boolean) =
                forRenderer(owner) {
                    this@MainActivity.onStreamHeader(header, desktopIndependent)
                }
        }

    /**
     * Switches the viewing mode without touching the Activity orientation.
     *
     * Exactly like a desktop remote-control viewer: the desktop is **not** turned. Only the fit
     * changes — landscape contains the whole desktop, portrait gives the picture the phone's short
     * side as its width so the desktop fills the upright phone edge to edge. The picture itself is
     * **never rotated**: the desktop stays upright and the black bars absorb the slack, exactly like
     * a desktop remote-control viewer.
     *
     * The switch is a real [ActivityInfo.setRequestedOrientation] flip, so the window is re-laid out
     * by Android and the new screen box arrives through the root's layout listener. The video surface
     * is rebuilt by the renderer, which costs a brief flicker; keeping the old in-place 90° turn (an
     * earlier revision) avoided that flicker but produced a picture lying on its side, which is the
     * opposite of the point of the button.
     */
    private fun toggleDisplayRotation() {
        displayRotated = !displayRotated
        touchController?.cancel()
        requestedOrientation = if (displayRotated) {
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
        } else {
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        }
        // 标签几秒后自己隐藏，所以"现在是竖屏观看"这件事必须靠高亮，而不是靠那行字。
        if (::rotationButton.isInitialized) rotationButton.active = displayRotated
        // The relayout arrives asynchronously; refreshRemoteViewport() is re-run from the root's
        // layout listener once the new bounds are known, so there is nothing to do here yet.
        showStatus(
            if (displayRotated) "竖屏观看：画面横向铺满，上下留黑边，可双指缩放/拖动，点「旋转」切回"
            else "横屏观看：桌面已恢复完整适配",
        )
    }

    /**
     * Re-fits the picture after the screen box changed (orientation flip, keyboard, first layout).
     *
     * Every layer that has to line up — the video, the touch surface and the cursor — is driven from
     * the same transform, so they can never disagree about where the desktop is.
     *
     * ## Reset only when the box really changed shape
     *
     * A blank re-fit here is what silently killed pinch-zoom: this method is reachable from the
     * root's layout listener, and `applyTransform` itself writes layout parameters, so a layout pass
     * could arrive *during* a two-finger gesture and snap the zoom back to 1 before the user ever saw
     * it move. Now the zoom is only dropped when the **shape** flips (landscape <-> portrait), which
     * is the one case where the old zoom genuinely cannot be carried over; otherwise the current
     * scale and pan survive untouched.
     */
    private fun refreshRemoteViewport(force: Boolean = false) {
        val trackpad = touchController ?: return
        val rootWidth = remoteRoot.width
        val rootHeight = remoteRoot.height
        val wasPortrait = trackpad.viewport.isPortraitBox
        val nowPortrait = rootHeight > rootWidth
        val shapeChanged = force || wasPortrait != nowPortrait
        applyRemoteLayerRotation()
        trackpad.viewport.setRootSize(rootWidth, rootHeight)
        trackpad.viewport.refreshGeometry()
        if (shapeChanged) {
            // A new shape has no meaningful previous zoom/pan: start from a plain contain-fit so the
            // whole desktop is visible and the user can pinch in from there.
            trackpad.viewport.resetForFit(PORTRAIT_START_ZOOM)
        } else {
            // Same shape (a panel opened, the surface re-measured, a frame arrived): keep the zoom
            // and pan the user is holding, and just re-apply them against the new bounds.
            trackpad.viewport.refresh()
        }
        restoreViewportAfterReconnect(trackpad.viewport)
        // Re-assert the active input mode, so an orientation flip or a resize cannot leave the
        // trackpad holding the surface while the UI still says direct touch is on.
        if (directInputMode) applyDirectInputMode(true)
        // The picture moved. The pointer is stored as a *normalised* fraction of the desktop, so the
        // same fraction now sits at different screen pixels — but this **must not** be answered by
        // sending a MOUSE_MOVE to the host.
        //
        // ★ Why not: the host injects pointer moves with `SendInput(MOUSEEVENTF_ABSOLUTE)`, i.e. it
        // physically moves the real Windows cursor. Re-sending on every layout pass therefore seized
        // the user's own mouse — the "the virtual mouse keeps fighting my real mouse" report — and
        // because the host also polls the real cursor every loop (`query_cursor_state`) and streams
        // it back, the two then chased each other. A relayout is a *local* event (a rotation, a panel
        // opening); it is not the user pointing at anything, so it must not touch the remote at all.
        //
        // The overlay is redrawn locally from the last normalised value instead. That keeps the
        // marker honest if a finger moved it before the rotation, and costs the PC nothing.
        //
        // ★ Twice, on purpose. Applying the transform writes layout parameters, and Android can run
        // another layout traversal from inside that write — the traversal re-enters this method while
        // the geometry write is still in progress, so the immediate redraw below can still be looking
        // at the previous box. The posted pass runs after the traversal has finished and is therefore
        // the authoritative one. Before this, a rotation left the cursor on the old mapping until the
        // user happened to pinch, which re-applied the transform.
        reflectRemotePointerAfterRelayout()
        remoteRoot.post { reflectRemotePointerAfterRelayout() }
    }

    /**
     * Redraws the on-screen pointer marker after a relayout, **without** notifying the host.
     *
     * Purely local: it maps the last normalised pointer through the new geometry so the marker lands
     * on the pixel the pointer now occupies. Nothing is sent, because a layout change is not the user
     * moving the pointer, and any MOUSE_MOVE would move the real cursor on the PC (see the call site).
     * When the pointer has never been placed there is nothing to draw — the next touch will do it.
     */
    private fun reflectRemotePointerAfterRelayout() {
        val (remoteX, remoteY) = lastRemotePointer ?: return
        positionRemoteCursorFromRemote(remoteX, remoteY)
    }

    /**
     * Keeps the pop-up layers un-rotated and re-sized.
     *
     * Nothing here turns anything: an earlier revision rotated the toolbar and the stats panel by
     * −90° about the root's centre, which moved them clean off the screen — that is the "after
     * rotating, all the buttons disappeared" report. The toolbars are plain children of the root and
     * follow the Activity's orientation for free: with the phone upright, a `TOP or END` toolbar sits
     * on the physical right edge, where a thumb expects it.
     *
     * The only real work is re-sizing: the on-screen keyboard, the shortcut panel and the type-in
     * panel measure themselves against the screen, and an orientation flip changes how much room the
     * picture leaves them.
     */
    private fun applyRemoteLayerRotation() {
        applyRemoteOverlaySizes()
    }

    /**
     * Remembers the current zoom + pan so a reconnect can give them back.
     *
     * Called from [releaseRemoteRenderer] before the controller is disposed — the last moment the
     * numbers still exist. A no-op when there is no live viewport, or when the geometry is not fully
     * known yet (nothing worth saving: a snapshot of "0x0 desktop at contain-fit" would only ever be
     * discarded by the match test, but storing it would overwrite a real one).
     */
    private fun captureViewportState() {
        val viewport = touchController?.viewport ?: return
        val state = viewport.snapshotState()
        if (state.contentWidth <= 1 || state.contentHeight <= 1) return
        if (state.viewportWidth <= 1 || state.viewportHeight <= 1) return
        savedViewportState = state
        app.diagnosticLog.append(
            "renderer",
            "viewport state saved: scale=${state.scale} " +
                "pan=(${state.translationX.toInt()},${state.translationY.toInt()}) " +
                "on ${state.contentWidth}x${state.contentHeight}@" +
                "${state.viewportWidth}x${state.viewportHeight}",
        )
    }

    private fun releaseRemoteRenderer() {
        // ★★ Take the snapshot **before** the controller is disposed: this is the last moment the
        //   zoom/pan still exist, and it is the only place all teardown paths pass through
        //   (background suspend, session death, manual disconnect, Activity destruction). Missing
        //   one of them would mean "the zoom reset itself" on exactly that path.
        captureViewportState()
        pendingViewportRestore = null
        lastStreamHeader = null
        streamGeometry = RemoteStreamGeometry()
        touchController?.dispose()
        touchController = null
        directTouchController?.cancel()
        directTouchController = null
        // ★ Release any held modifier *while the sender is still alive*: a held Ctrl/Shift/Alt/Win
        //   now lives on the desktop, and tearing the session down without the key-up would leave it
        //   stuck down for whatever the user does next. (The Host also releases injected keys when
        //   the session ends, but the client's own state has to be cleared either way.)
        if (::onScreenKeyboard.isInitialized) onScreenKeyboard.releaseModifiers()
        remoteKeySender = null
        // ★ `displayRotated` 不在这里复位：它是"观看方向"这个 UI 状态的标记，不是渲染器的。
        //   后台自动恢复的路径会调用本函数但**不**退出远程模式，那时把方向标记清掉，会让
        //   窗口还竖着、而代码以为在横屏。
        val hdrLayer = hdr10VideoLayer
        hdr10VideoLayer = null
        hdrLayer?.unbind()
        renderer?.let { readyRenderer ->
            remoteVideoLayer.removeView(hdrLayer ?: readyRenderer)
            hdrLayer?.removeView(readyRenderer)
            readyRenderer.release()
        }
        renderer = null
    }

    private fun failConnectionPreparation(error: Throwable) {
        connectionPreparing = false
        watchdogHandler.removeCallbacks(preparationWatchdog)
        releaseSessionKeyboard()
        session?.close("WebRTC 初始化失败")
        session = null
        RemoteSessionService.stop(this)
        connectButton.isEnabled = true
        disconnectButton.isEnabled = false
        codecProbeButton.isEnabled = true
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        releaseRemoteRenderer()
        leaveRemoteMode()
        showStatus("WebRTC 初始化失败：${error.message ?: error.javaClass.simpleName}", true)
    }

    override fun onStatus(message: String) = postUi { showStatus(message) }

    override fun onVideoTrack(track: VideoTrack) = postUi {
        if (session == null) return@postUi
        val owner = renderer ?: return@postUi
        detachRemoteTrack()
        remoteTrack = track
        val firstSinkFrame = AtomicBoolean(false)
        lateinit var sink: VideoSink
        sink = VideoSink { frame ->
            if (remoteVideoSink !== sink) return@VideoSink
            lastFrameAtMs.set(SystemClock.elapsedRealtime())
            if (firstSinkFrame.compareAndSet(false, true)) {
                app.diagnosticLog.append(
                    "renderer",
                    "first sink frame=${frame.buffer.width}x${frame.buffer.height} rotation=${frame.rotation}",
                )
            }
            owner.onFrame(frame)
        }
        remoteVideoSink = sink
        track.addSink(sink)
        showStatus("VideoTrack 已连接，等待 StreamHeader…")
    }

    override fun onStreamHeader(header: StreamHeader, desktopIndependent: Boolean) = postUi {
        // The stream is up, so a subscription can now actually be delivered. The panel may well have
        // been left open across a reconnect, and this is what restores the "编码耗时" readout then.
        syncHostTelemetrySubscription()
        updateSoundButton()
        // Keep the desktop size for the geometry readout — see `lastStreamHeader`.
        lastStreamHeader = header
        val rate = if (header.rateControl == VideoRateControl.FIXED_QUALITY) {
            "固定质量 ${header.quality} · 网络 ${header.bitrateBps / 1_000_000.0} Mbps"
        } else {
            "${header.bitrateBps / 1_000_000.0} Mbps CBR"
        }
        showStatus("${header.codec} ${header.width}×${header.height} · ${header.fpsNum} FPS · $rate")
        val change = streamGeometry.onHeader(header.width, header.height, desktopIndependent)
        if (change == RemoteStreamGeometry.HeaderChange.REPEATED) return@postUi
        val first = change == RemoteStreamGeometry.HeaderChange.FIRST
        if (first && desktopIndependent) renderer?.useDesktopGeometry()
        val viewport = touchController?.viewport
        val resized = change == RemoteStreamGeometry.HeaderChange.DESKTOP_CHANGED ||
            (change == RemoteStreamGeometry.HeaderChange.LEGACY_UPDATE && viewport != null &&
                header.width != viewport.contentWidth && header.height != viewport.contentHeight)
        viewport?.setContentSize(header.width, header.height)
        // 会话确实立起来了、viewport 也知道了几何 —— 此刻才谈得上装输入控制器。
        reassertInputMode()
        if (first) {
            // Only a new renderer/session can consume a reconnect snapshot. Repeated headers and
            // desktop changes during this session must never replay it.
            pendingViewportRestore = savedViewportState
            savedViewportState = null
            if (viewport != null && !restoreViewportAfterReconnect(viewport)) viewport.resetForFit()
            if (!firstFrameDrawn.get()) {
                bindingHandler.postDelayed(firstFrameWatchdog, FIRST_FRAME_WATCHDOG_MS)
            }
        } else if (resized) {
            pendingViewportRestore = null
            viewport?.resetForFit()
            app.diagnosticLog.append(
                "renderer",
                "desktop resized to ${header.width}x${header.height}, viewport refit",
            )
        }
        touchController?.syncPointerPosition()
        if (desktopIndependent) {
            positionRemoteCursor()
            reflectRemotePointerAfterRelayout()
        }
    }

    /**
     * Puts the pre-disconnect zoom and pan back after a reconnect, when they still mean something.
     *
     * ## The test
     *
     * A saved state is replayed only when **both** pairs of numbers still match what this session
     * reports:
     *
     *  * the desktop size (`header.width` × `header.height`) — the host's captured output. A different
     *    size means a different screen or a resolution change, and the old zoom means nothing on it.
     *  * the screen box the view is being shown in (the phone's current shape) — a rotation changes
     *    where the pan may even point, so a landscape view cannot be replayed into a portrait one.
     *
     * Both are exact comparisons. A near-miss is not a near-match: half of the picture's geometry
     * matching is precisely the case that restores a view pointed at nothing.
     *
     * @return true when the state was applied or is waiting for layout; false when it does not apply.
     */
    private fun restoreViewportAfterReconnect(viewport: RemoteViewportController): Boolean {
        val saved = pendingViewportRestore ?: return false
        val contentWidth = viewport.contentWidth
        val contentHeight = viewport.contentHeight
        val rootWidth = remoteRoot.width
        val rootHeight = remoteRoot.height
        val replay = classifyViewportReplay(saved, contentWidth, contentHeight, rootWidth, rootHeight)
        if (replay == ViewportReplay.WAIT_FOR_LAYOUT) return true
        pendingViewportRestore = null
        if (replay == ViewportReplay.REFIT) {
            app.diagnosticLog.append(
                "renderer",
                "viewport state not restored: saved ${saved.contentWidth}x${saved.contentHeight}@" +
                    "${saved.viewportWidth}x${saved.viewportHeight} scale=${saved.scale} " +
                    "but now ${contentWidth}x${contentHeight}@${rootWidth}x$rootHeight",
            )
            return false
        }
        viewport.restoreState(saved)
        app.diagnosticLog.append(
            "renderer",
            "viewport state restored: scale=${saved.scale} " +
                "pan=(${saved.translationX.toInt()},${saved.translationY.toInt()}) " +
                "on ${contentWidth}x${contentHeight}@${rootWidth}x$rootHeight",
        )
        // The pointer is stored normalised, so it is still correct — but where it lands on screen
        // just changed. Redraw it locally; a relayout must never move the host's cursor.
        reflectRemotePointerAfterRelayout()
        return true
    }

    /**
     * The Host's list of acceptable resolutions, sent only when the client advertised
     * CLIENT_FLAG_DISPLAY_MODES. Stored for the picker; nothing is shown here on purpose, so a
     * mid-session re-report (the virtual display coming up or going away) never interrupts the user
     * with a popup.
     */
    override fun onDisplayModes(modes: top.ozaoza.remoe.protocol.DisplayModes) = postUi {
        displays.modes = modes
        // ★ 0.7.32: 勾了「存在实体屏时默认开启虚拟屏」就替用户请求一次（判据见那个方法）。
        maybeAutoOpenVirtualDisplay()
        // ★ 0.7.33: 同一个时机告诉主机"画面里要不要带系统光标"。
        maybePushCursorCompositing(modes)
    }

    /**
     * The Host's clipboard history (0.8.15+), newest first.
     *
     * ★ Rebuilds the open dialog rather than appending: the Host always sends the whole list, and a
     * rebuild is what keeps "newest first" and the byte/count limits authoritative on its side.
     * ★ Does nothing when the dialog is closed: the list is kept for the next open.
     */
    override fun onClipboardHistory(
        history: top.ozaoza.remoe.protocol.ClipboardHistory,
    ) = postUi {
        clipboardHistory = history
        if (clipboardHistoryDialog?.isShowing == true) {
            clipboardHistoryRenderer?.invoke()
        }
    }

    /**
     * ★★★ 0.7.33: 告诉主机"画面里要不要带系统光标"。
     *
     * 判据只有一条：[DisplayModes.cursorCompositing] —— 主机认识这条消息。★ 旧主机会因为
     * 不认识的 `input type` **结束会话**，所以这一条是"掉线"与"什么都不发生"之间的分界；
     * 而"什么都不发"本身是安全的（主机保持它一直以来的行为）。
     *
     * ★ **每个会话至少发一次**：主机那边的状态是会话级的，每一段会话都从"客户端没说过"开始。
     * ★ 只在值变化时发 —— DisplayModes **每 2 秒重报一次**，不设这道闸门就是每 2 秒发一条。
     */
    private fun maybePushCursorCompositing(modes: top.ozaoza.remoe.protocol.DisplayModes) {
        if (!modes.cursorCompositing) return
        // 勾了虚拟光标 ⇒ 自己画，请主机**不要**合成；不勾 ⇒ 画面里要有真实光标。
        val wantsSystemCursor = !showVirtualCursor
        if (cursorCompositingSentFor == wantsSystemCursor) return
        val sent = session?.sendSetCursorCompositing(wantsSystemCursor) == true
        if (sent) {
            cursorCompositingSentFor = wantsSystemCursor
            app.diagnosticLog.append(
                "cursor",
                "asked the host for cursor compositing=$wantsSystemCursor",
            )
        }
    }

    /** 会话中改了设置就立刻重发一次（和上次不同才会真的发出去；不在会话里就什么都不做）。 */
    private fun pushCursorCompositingPreference() {
        val modes = displayModes ?: return
        maybePushCursorCompositing(modes)
    }

    /**
     * ★★★ 0.7.32: 替用户请求虚拟屏 —— 开始界面「设置」里那个勾的执行点。
     *
     * 三个条件与「屏幕」面板里那个入口**完全同一套判据**（别在这里另写一份）：
     *
     *   [DisplayModes.virtualRequestable] 主机认识这个请求。★ 旧主机会因为不认识的
     *     `input type` **结束会话**，所以这一条是"掉线"与"什么都不发生"之间的分界。
     *   [DisplayModes.physicalPresent] 主机此刻有实体屏。没有实体屏时虚拟屏要么已经在服务、
     *     要么主机的策略自己会开 —— 这时请求是空转。
     *   [DisplayModes.adjustable] 为 false 才需要请求（虚拟屏已经在服务就不必了）。
     *
     * ★ 每个会话只请求一次（[SessionDisplays.takeAutoRequest]，按实际连接重置）：
     *   DisplayModes **每 2 秒重报一次**，没有这道闸门就是每 2 秒发一条重复请求。
     *   即使发送失败也置位 —— 失败已经有 toast 与日志，反复重试只会刷屏。
     */
    private fun maybeAutoOpenVirtualDisplay() {
        if (!displays.takeAutoRequest(autoOpenVirtualDisplayEnabled)) return
        val sent = session?.sendRequestVirtualDisplay(true) == true
        app.diagnosticLog.append("display", "auto-open virtual display: requested=$sent")
        toast(if (sent) "正在开启虚拟屏…" else "开启虚拟屏的请求没能发出去")
    }

    /**
     * The Host's list of capturable screens. Stored only; the picker is opened on demand, so a
     * mid-session re-report never interrupts the user with a popup.
     */
    override fun onDisplayTargets(targets: top.ozaoza.remoe.protocol.DisplayTargets) = postUi {
        displays.targets = targets
    }

    override fun onCodecSupport(
        support: top.ozaoza.remoe.protocol.CodecSupport,
    ) = postUi {
        codecSupport = support

        // The picker reads [codecSupport]; the diagnostic line is what makes "the host offered X and
        // chose Y" answerable after the fact, which is the only way to tell a negotiation bug from a
        // decoder problem.
        app.diagnosticLog.append(
            "codec",
            "Host offered=" + support.entries.joinToString("|") {
                it.codec.name + (if (it.hardware) "(hw)" else "") +
                    (if (it.supported) "" else "(unavailable)")
            } + " chosen=" + support.current.name,
        )
    }

    override fun onPerformanceStats(stats: RtcPerformanceStats) = postUi {
        renderPerformanceStats(stats)
    }

    override fun onDiagnostics(summary: String) = postUi {
        diagnosticsView.text = "$summary\n\n${app.diagnosticLog.snapshot()}"
    }

    /**
     * 收掉会话与渲染器，但**保留远程模式的界面**，并置 `resumePending` 等回前台重建。
     *
     * 两条路径共用：**主动挂起**（后台太久）与**后台死亡**（host / ICE 报错）。两处都绝不能
     * `leaveRemoteMode()` —— 那会让用户回到前台时看到一块空地、还得自己重连，正是要修的那件事。
     */
    private fun releaseSessionKeepingRemoteMode(reason: String) {
        connectionPreparing = false
        watchdogHandler.removeCallbacks(preparationWatchdog)
        releaseSessionKeyboard()
        touchController?.cancel()
        detachRemoteTrack()
        val dying = session
        session = null
        closeSessionOffMainThread(dying, reason)
        RemoteSessionService.stop(this)
        setPerformanceStatsVisible(false)
        connectButton.isEnabled = true
        disconnectButton.isEnabled = false
        codecProbeButton.isEnabled = true
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        // ★ 挂起时把渲染器一起放掉，让下一个会话拿到**全新的** EGL surface / 解码表面。
        //
        //   上一版出于"这里会阻塞主线程"的顾虑而刻意保留了它 —— 阻塞的**真正原因**已经找到
        //   并修掉了（`TextureViewVideoRenderer.onSurfaceTextureDestroyed` 里那次
        //   `ThreadUtils.awaitUninterruptibly`，见归档铁律 80），所以这里可以放心拆。
        //   ★ 而且**必须**拆：真机上"手动断开重连一直黑屏、只有杀掉进程才能恢复"说明
        //   留用的那份渲染器已经进了坏状态，复用它会一直黑下去；换新的才回得来。
        //   放掉之后 `ensureRemoteRenderer()` 会重建渲染器 / 触摸控制器 / remoteKeySender
        //   （三者都在那里创建），所以不会有"清了没人重建"的问题。
        releaseRemoteRenderer()
        resumePending = true
    }

    override fun onConnectionReplaced(reporter: RtcSession) = postUi {
        // A media failure can detach the old session before the WSS close reaches the UI.
        if (session === reporter || (userWantsConnected && replacementOwner.matches(reporter.replacementKey))) {
            app.diagnosticLog.append("lifecycle", "takeover: stopped current session or pending recovery")
            stopReplacedSession()
        }
    }

    private fun stopReplacedSession() {
        val message = "这台电脑已被同账号的新连接接管。请手动连接；不会自动重连。"
        disconnect(message)
        showStatus(message, true)
        if (appInForeground) toast(message)
    }

    override fun onLinkCheck(reporter: RtcSession) {
        // Check the route only on a quiet link, and recheck ownership and traffic on the UI thread.
        if (!reporter.linkQuiet(lastPictureFrameAtMs(reporter))) return
        postUi {
            if (session !== reporter || !userWantsConnected || lastConnection?.hostId == null ||
                !appInForeground || takeoverDialog != null || takeoverCall != null) return@postUi
            val switched = routes?.switchTime()
            if (!reporter.linkSilent(lastPictureFrameAtMs(reporter), switched)) return@postUi
            app.diagnosticLog.append("network", "Silent direct path; validated handover=${switched != null}")
            resumePending = false
            resumeConnectionNow("原有直连没有响应，正在重新连接", handover = switched != null)
        }
    }

    override fun onError(message: String) {
        // ★★ 有两件事必须在**跳回主线程之前**就定下来，否则判断全错。
        //
        // ① **当时在不在前台。** 这个回调来自 RTC 线程，而 `postUi` 的 runnable 要等主线程有空
        //    才执行；App 被冻结时它可能一直排到**用户已经回到前台之后**才轮到。那一刻再读
        //    `appInForeground` 已经是 true，于是走"前台正常报错"分支、把界面整个拆掉 ——
        //    真机表现就是：切后台/关屏回来之后，连接已经是断开状态，还得自己重连。
        //    （这正是上一版没修好的原因：判据读的是**执行时**的前台状态，而不是**事发时**的。）
        //
        // ② **这条错误属于哪个会话。** 等它被执行时，会话可能已经被换掉了（比如 onStart 里刚
        //    重建过一个新会话）。迟到的旧错误不代表当前状态，必须丢掉 —— 否则它会把刚建好的
        //    新会话一起拆掉，看起来就是"重连了一下又断"。
        val wasInForeground = appInForeground
        val reporter = session
        postUi {
            if (reporter == null || session !== reporter) {
                app.diagnosticLog.append(
                    "lifecycle",
                    "ignoring a late error from a session that is no longer current: $message",
                )
                return@postUi
            }
            if (reporter.wasReplaced) {
                stopReplacedSession()
                return@postUi
            }
            if (userWantsConnected && lastConnection != null) {
                // ★★ 关键的一条：**不要把人踢回选择界面让他自己重连。**
                //
                // 会话死掉的原因绝大多数是"后台待久了"或"链路抖了一下"，两者都不需要用户介入。
                // 之前的做法是拆掉界面、显示错误，用户回来看到的就是断开状态 —— 正是要修的。
                app.diagnosticLog.append("lifecycle", "session failed: $message")
                releaseSessionKeepingRemoteMode(message)
                if (wasInForeground) {
                    // 人已经在看着屏幕了，不必等下一次 onStart，立刻重连。
                    // （重试预算在 resumeConnectionNow 里判，超了它会自己收尾并报错。）
                    resumePending = false
                    resumeConnectionNow("会话失败：$message")
                }
                return@postUi
            }
            finishFailedSession(message)
        }
    }

    /**
     * 恢复连接。
     *
     * `onStart`（回前台）与 `onError`（失败自动重试）共用同一条路径 —— 否则重试会走一条和正常
     * 连接不同的代码，而那条路平时没人测。
     *
     * ★★ 两件事都在这里做，别处不要再各写一遍：
     *   ① **重新申请邀请**（见 [ConnectionRequest] 的说明：旧的不能用）；
     *   ② **重试预算**。`autoResumeAttempts` 只在这个函数里递增 —— 预算只有一个来源，
     *      才不会出现"A 处加了 B 处忘了"这种漏算。
     */
    private fun resumeConnectionNow(reason: String, handover: Boolean = false) {
        if (takeoverDialog != null || takeoverCall != null) return
        if (session?.wasReplaced == true) {
            stopReplacedSession()
            return
        }
        val request = lastConnection ?: return
        val generation = resumeRetryGeneration.get()
        val attempt = autoResumeAttempts.incrementAndGet()
        if (attempt > MAX_AUTO_RESUME_ATTEMPTS) {
            autoResumeAttempts.set(0)
            // ★ keepIntent = true：额度用光只说明"这一轮没成功"，不代表用户改主意了。
            //   保留 lastConnection 与 userWantsConnected，用户下次回前台会再开一轮。
            finishFailedSession(
                "自动恢复失败（已试 $MAX_AUTO_RESUME_ATTEMPTS 次）：$reason",
                keepIntent = true,
            )
            return
        }
        app.diagnosticLog.append(
            "lifecycle",
            "auto-resuming ($attempt/$MAX_AUTO_RESUME_ATTEMPTS): $reason",
        )
        // 与挂起路径对称：重建前先放掉旧的渲染器/输入控制器（它们在 startSession 里重建）。
        releaseSessionKeyboard()
        releaseRemoteRenderer()
        val dying = session
        session = null
        // ★★ 顺序不能变，而且必须在**同一个后台任务**里串起来：
        //   ① 先把旧会话彻底收干净（它的 PeerConnection 属于旧运行时）；
        //   ② 再重建运行时 —— 旧会话还活着就 release 掉 EglBase/工厂，会崩；
        //   ③ 最后回主线程去申请新邀请并连接。
        resetRuntimeBeforeNextSession = true
        app.diagnosticLog.append(
            "lifecycle",
            "resume: closing the old session (${if (dying == null) "none" else "present"})",
        )
        closeSessionOffMainThread(dying, "正在重连") {
            app.diagnosticLog.append("lifecycle", "resume: old session closed, back to the main thread")
            // 会话收干净了再回主线程继续（重建运行时交给 startSession 的 executor，
            // 那里天然排在"旧会话已释放"之后，顺序不用再手工保证）。
            postUi {
                if (generation == resumeRetryGeneration.get() && takeoverDialog == null && takeoverCall == null) {
                    startResumeWithFreshInvite(request, handover)
                }
            }
        }
    }

    /**
     * 重建整个 WebRTC 运行时。**只在"管线已经不可信"的路径上调用**（恢复 / 重试 / 首帧看门狗）。
     *
     * ★ 真机症状逼出来的：黑屏时**换渲染器也没用**（手动断开重连会建全新渲染器），
     *   **只有杀掉进程才能恢复**。杀进程唯一重置的就是这一层 —— 全链路里其它东西
     *   （渲染器、会话、邀请）每次都是新的，只有共享 EGL context 与解码器工厂是进程级的。
     *   典型原因是屏幕熄灭后 **EGL context 丢失**，而 libwebrtc 的 EglBase 不会自愈。
     *
     * ★ 重建一次要几百毫秒，所以正常连接/正常断开都不动它。
     */
    private fun rebuildRuntimeAfterFailure() {
        runCatching { app.resetRtcRuntime() }
            .onSuccess { app.diagnosticLog.append("lifecycle", "WebRTC runtime rebuilt") }
            .onFailure {
                app.diagnosticLog.append("lifecycle", "runtime rebuild failed: ${it.message}")
            }
    }

    /**
     * 恢复的后半段：**申请一份新邀请**再连（必须跑在主线程，会碰 UI 与 token）。
     *
     * ★★ 为什么带 [attempt] 并且会重试：**恢复常常发生在网络"刚醒但还没通"的那几秒**。
     *   真机日志抓到过这个形态 —— 用户开屏的那一刻，
     *   `[signal] 无法连接 WSS 信令服务器 (SocketException)` 与 `auto-resuming (1/2)` 相差 35ms。
     *   而恢复的第一件事就是**用 HTTP 去申请新邀请**，这一步当时必然失败。
     *   失败一次就放弃，等于"用户一开屏就恢复 ⇒ 必然失败"。
     */
    private fun startResumeWithFreshInvite(request: ConnectionRequest, handover: Boolean) {
        // 重试是"一次性闭包"，可能落在用户已经手动连上之后 —— 那时必须丢掉，
        // 否则会再建一个会话，和现有那个打架。
        if (session != null || !userWantsConnected || lastConnection !== request) {
            app.diagnosticLog.append("lifecycle", "resume: dropped, a session is already up")
            return
        }
        val hostId = request.hostId
        if (hostId == null) {
            // 手工粘贴邀请进来的连接：没有 hostId 就申请不到新的，只能用原来那份（可能会被拒）。
            app.diagnosticLog.append("lifecycle", "resume: no hostId, reusing the saved invite")
            startSession(request.invite, request.config, request.audioBitrateKbps)
            return
        }
        val retry = InviteRetryWindow(automatic = true, handover = handover)
        requestInviteWithRetry(hostId, 1, TAG_RESUME, retry = retry) { freshInvite ->
            val parsed = runCatching { InviteParser.parse(freshInvite) }.getOrNull()
            if (parsed == null) {
                // 服务器给了东西但解不开：不是"等一等"能解决的，重试没有意义。
                finishFailedSession("恢复失败：服务器返回的邀请无效")
                return@requestInviteWithRetry
            }
            // 把新邀请也存回去，下一次恢复仍然要重新申请（它同样是一次性的）。
            lastConnection = request.copy(invite = parsed)
            startSession(parsed, request.config, request.audioBitrateKbps)
        }
    }

    /**
     * 在**后台线程**上收掉会话。
     *
     * ★ 不能直接在主线程调 `RtcSession.close()`：它内部会 `peer.dispose()`、
     *   释放数据通道与信令 socket —— 都是要等原生线程收尾的调用。App 在后台被冻结时，
     *   那些线程可能根本没被调度，主线程就会一直等下去 ⇒ 真机上已经出现过一次
     *   「remoe 无响应」（ANR），而它正是发生在后台挂起收会话的那条路上。
     *
     * `close()` 自身幂等（`@Synchronized` + `stopped` 守卫），所以即使有人也调了一次也无害。
     */
    private fun closeSessionOffMainThread(
        dying: RtcSession?,
        reason: String,
        then: (() -> Unit)? = null,
    ) {
        if (dying == null && then == null) return
        Thread({
            if (dying != null && !dying.isClosed) runCatching { dying.close(reason) }
            then?.invoke()
        }, "remoe-session-close").start()
    }

    /**
     * 前台确认失败：拆干净、退回选择界面并把原因显示出来。
     *
     * ★★ [keepIntent] 的分野（2026-09-29 补）：
     *   自动恢复把额度用光时**不该**顺手把"用户想连着"这件事也抹掉。
     *   抹掉的后果是：用户切回前台、看到控制面板、再点连接 —— 或者啥都不点，
     *   指望它自己回来 —— 都没用，因为 `lastConnection` 已经没了、`userWantsConnected`
     *   也成了 false。而真正没好的往往只是**服务端那边的占用还没释放**。
     *   ⇒ 额度耗尽时保留意图（下次回前台仍会自动试），只在"用户主动断开"
     *   或"确实连不了（邀请无效 / 参数错误）"时才彻底放弃。
     */
    private fun finishFailedSession(message: String, keepIntent: Boolean = false) {
        // ★★ 这一行是补上的：它曾经什么都不写。
        //   真机日志就是这样"断在半句话"的：`auto-resuming (1/2)` 之后一行都没有，
        //   因为走到这里的所有分支都不留痕 —— 于是只能靠猜（而我已经猜错四次）。
        //   凡是"终结一条路径"的地方，都必须留下"是谁终结了它、为什么"。
        app.diagnosticLog.append(
            "lifecycle",
            "session giving up: $message (keepIntent=$keepIntent)",
        )
        connectionPreparing = false
        watchdogHandler.removeCallbacks(preparationWatchdog)
        releaseSessionKeyboard()
        touchController?.cancel()
        detachRemoteTrack()
        val dying = session
        session = null
        closeSessionOffMainThread(dying, "会话已结束")
        RemoteSessionService.stop(this)
        setPerformanceStatsVisible(false)
        connectButton.isEnabled = true
        disconnectButton.isEnabled = false
        codecProbeButton.isEnabled = true
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        releaseRemoteRenderer()
        // ★ 额度耗尽的那条路保留"用户想连着 + 连接参数"，让下一次回前台/下一次 onError
        //   还能自己再试一轮；用户主动断开与"确实连不了"仍然彻底放弃。
        if (!keepIntent) {
            userWantsConnected = false
            resumePending = false
            lastConnection = null
        } else {
            autoResumeAttempts.set(0)
        }
        leaveRemoteMode()
        showStatus(message, true)
    }

    private fun onFirstFrameRendered() {
        // ★ 这一行是"帧真的被画出来了"的唯一标记，和 sink 里的 `first sink frame` 配成一对：
        //   有 sink frame、没有这一行 ⇒ 帧解出来了但**画不出来**（EGL/表面侧）。
        //   两者都没有 ⇒ 帧根本没到（接收/解码侧）。上一轮排查全靠猜，就是因为缺这一对标记。
        firstFrameDrawn.set(true)
        autoResumeAttempts.set(0)
        bindingHandler.removeCallbacks(firstFrameWatchdog)
        app.diagnosticLog.append("renderer", "first frame rendered")
        showStatus("第一帧已渲染")
    }

    private fun onFrameResolutionChanged(width: Int, height: Int, rotation: Int) {
        app.diagnosticLog.append("renderer", "resolution=${width}x$height rotation=$rotation")
        // WebRTC can rotate its decoded frame independently of the viewport; raw HDR cannot.
        if (rotation != 0) hdr10VideoLayer?.disableHdr()
        else if (hdr10VideoLayer != null) touchController?.viewport?.setVideoBufferSize(width, height)
        // In legacy mode decoded size still drives the viewport. In bit8 mode EGL draws the new
        // frame, but layout, cursor and hit testing continue to use the real desktop header.
        if (!streamGeometry.acceptsDecodedViewportSize) return
        touchController?.viewport?.setContentSize(width, height)
        positionRemoteCursor()
        touchController?.refreshPointerPosition()
    }

    /**
     * Draws the pointer at wherever the remote desktop currently keeps it.
     *
     * Called after any geometry change so the cursor is on screen before the first drag — an earlier
     * revision only revealed it on pointer movement, which left it invisible in a fresh session.
     */
    private fun positionRemoteCursor() {
        if (!remoteModeActive) return
        // ★ 0.7.33: 尺寸与可见性都由设置决定，所以在这里一并应用 —— 几何变化本来就不频繁，
        //   而且它保证"进会话时"和"改设置时"走的是同一段代码。
        applyRemoteCursorSize()
        applyRemoteCursorVisibility()
        touchController?.refreshPointerPosition()
    }

    /** ★ 0.7.33: 虚拟光标只在"会话中 + 设置里勾着"时可见（见 VideoConnectionSettings）。 */
    private fun applyRemoteCursorVisibility() {
        val wanted = if (remoteModeActive && showVirtualCursor) View.VISIBLE else View.GONE
        // ★ 必须判差值：这个方法会被"每次指针移动"调到，而 setVisibility **值相同时也
        //   会 requestLayout + invalidate** —— 每帧重新布局一次正是这个项目一直在躲的东西。
        if (remoteCursor.visibility != wanted) remoteCursor.visibility = wanted
    }

    /**
     * ★ 0.7.33: 光标大小。
     *
     * `RemoteCursorView` 的路径是按 `width/BASE_WIDTH` 缩放的，所以改 layoutParams 的尺寸
     * 就是"整个光标等比放大"，不必碰绘制代码 —— 描边宽度它自己也按同一比例算了。
     */
    private fun applyRemoteCursorSize() {
        val scale = virtualCursorScalePercent / 100f
        val params = remoteCursor.layoutParams ?: return
        params.width = dp((RemoteCursorView.BASE_WIDTH * scale).toInt())
        params.height = dp((RemoteCursorView.BASE_HEIGHT * scale).toInt())
        remoteCursor.layoutParams = params
    }

    override fun onPause() {
        releaseHardwareKeys()
        releaseHeldScreenModifiers()
        super.onPause()
    }

    override fun onStop() {
        bindingForeground = false
        appInForeground = false
        if (takeoverConfirmation != null || takeoverCall != null) showTakeoverRetry()
        cancelManagedTakeover()
        bindingHandler.removeCallbacks(bindingPoll)
        // 后台先留着，超过阈值再挂起 —— 用户要的是"长时间切后台才暂停"，短切一次不值一次重连。
        bindingHandler.removeCallbacks(suspendWhenBackgrounded)
        bindingHandler.postDelayed(suspendWhenBackgrounded, BACKGROUND_SUSPEND_AFTER_MS)
        touchController?.cancel()
        if (session != null) {
            app.diagnosticLog.append(
                "lifecycle",
                "Activity stopped; retaining RtcSession (will resume on return)",
            )
        }
        super.onStop()
    }

    override fun onStart() {
        super.onStart()
        bindingForeground = true
        appInForeground = true
        bindingHandler.removeCallbacks(suspendWhenBackgrounded)
        if (activeBinding != null) scheduleBindingPoll(0)
        if (session?.wasReplaced == true) {
            stopReplacedSession()
            return
        }

        // ★ 判"连接还好不好用"，看的是**用户能感知的那件事**：还有没有画面在来。
        //
        // 不能只看会话对象的状态：进程在后台被冻结时 ICE 的超时回调根本没被执行，两边都还
        // "以为"连着，`onError` 从没来过、`isClosed` 也从没真过 —— 判据永远是"健康"，
        // 于是永不重连，用户回来只看到一张定格画面。
        //
        // ★★ 两条独立的时间线，缺一条就会漏掉一整类黑屏（2026-09-29 补）：
        //   - **曾经有帧**：`lastFrameAtMs > 0` 且距它已超过 [STALE_FRAME_AFTER_MS]
        //     ⇒ 画面停了（典型的"后台待久了 / 切网之后 ICE 没了"）。
        //   - **从未有帧**：`lastFrameAtMs == 0`，但**这次会话已经建立**超过
        //     [FIRST_FRAME_GRACE_MS] 而 `firstFrameDrawn` 仍是 false
        //     ⇒ "连上了却从来没画出来"。
        //     旧判据要求 `lastFrame > 0` 才认账，于是这一类**永远判成健康** ——
        //     host 侧日志显示会话健在、一直在推流，客户端却是一张黑屏，回前台也不重连。
        val now = SystemClock.elapsedRealtime()
        val lastFrame = lastPictureFrameAtMs(session)
        val sessionAge = if (sessionStartedAtMs.get() > 0) now - sessionStartedAtMs.get() else 0L
        val framesStopped = session != null && lastFrame > 0 &&
            now - lastFrame > STALE_FRAME_AFTER_MS
        val neverDrewAnything = session != null && lastFrame == 0L && !firstFrameDrawn.get() &&
            sessionAge > FIRST_FRAME_GRACE_MS
        // Returning from Wi-Fi settings must not tear down an ICE handover in progress.
        val sessionLooksStale = neverDrewAnything || (framesStopped && session?.isMigratingNetwork != true)
        if (session != null) {
            app.diagnosticLog.append(
                "lifecycle",
                "Activity started; session present, last frame " +
                    (if (lastFrame > 0) "${now - lastFrame}ms ago" else "never") +
                    ", age=${sessionAge}ms, drawn=${firstFrameDrawn.get()}," +
                    " stale(frames=$framesStopped neverDrew=$neverDrewAnything)",
            )
        }
        if (SessionResumePolicy.shouldResume(
                userWantsConnected = userWantsConnected,
                hasSavedRequest = lastConnection != null,
                sessionDiedInBackground = resumePending,
                sessionIsClosed = session?.isClosed == true,
                sessionLooksStale = sessionLooksStale,
            )
        ) {
            resumePending = false
            // `sessionLooksStale` 那条路下会话对象还在（只是已经没用了）；resumeConnectionNow
            // 会先把它收干净再重建。
            resumeConnectionNow("回到前台")
        }
    }

    override fun onDestroy() {
        runCatching { routes?.stop() }
        routes = null
        connectionPreparing = false
        releaseSessionKeyboard()
        session?.close("界面已销毁，连接已断开")
        session = null
        RemoteSessionService.stop(this)
        detachRemoteTrack()
        releaseRemoteRenderer()
        sensorManager?.unregisterListener(gravityListener)
        sensorManager = null
        gravitySensor = null
        probeExecutor.shutdownNow()
        bindingHandler.removeCallbacks(bindingPoll)
        bindingHandler.removeCallbacks(suspendWhenBackgrounded)
        bindingHandler.removeCallbacks(firstFrameWatchdog)
        watchdogHandler.removeCallbacks(preparationWatchdog)
        cancelPendingResumeRetries()
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus) {
            touchController?.cancel()
            releaseHardwareKeys()
            releaseHeldScreenModifiers()
        }
    }

    private fun releaseHeldScreenModifiers() {
        // A short time in the background can retain the session, not a held desktop key.
        // Only clear the latched modifiers; leave the keyboard panel and IME as they were.
        if (::onScreenKeyboard.isInitialized) onScreenKeyboard.releaseModifiers()
    }

    private fun detachRemoteTrack() {
        val sink = remoteVideoSink
        remoteVideoSink = null
        if (sink != null) remoteTrack?.removeSink(sink)
        remoteTrack = null
        // ★ 必须一起复位：留着上一会话的时间戳，新会话在收到第一帧之前就会被判成"好久没帧了"，
        //   于是刚回来又重连一次 —— 会变成来回重连的循环。
        lastFrameAtMs.set(0)
    }

    private fun lastPictureFrameAtMs(owner: RtcSession?): Long =
        maxOf(lastFrameAtMs.get(), owner?.lastHdr10FrameAtMs ?: 0L)

    private fun showStatus(message: String, error: Boolean = false) {
        statusView.setTextColor(if (error) Color.rgb(255, 130, 130) else Color.WHITE)
        statusView.text = message
    }

    private fun postUi(action: () -> Unit) {
        runOnUiThread { if (!isDestroyed) action() }
    }

    private fun enterRemoteMode() {
        remoteModeActive = true
        remoteTouchLayer.isFocusableInTouchMode = true
        remoteTouchLayer.requestFocus()
        // ★ NO `resetViewport()` here.
        //
        // The only reason this call existed was "a fresh session should start at contain-fit", but
        // it also threw away the zoom and pan the user had chosen, on **every** entry — including a
        // plain reconnect after the screen went off, which is exactly the case the user asked to
        // keep. The fit is now established where the geometry is actually known
        // (`onStreamHeader` → `restoreViewportAfterReconnect`, which falls back to contain-fit when
        // the saved state no longer applies), so there is nothing to do before the first frame.
        lastRemotePointer = null
        setRemoteMenuExpanded(false)
        // ★ 按"连接那一刻用户怎么拿设备"决定初始观看方向，而不是永远横屏进入。
        //
        // 竖着握就直接以竖屏观看进入：画面仍是正的、横向铺满、上下留黑边，和用户自己点一下
        // 「旋转」得到的完全一样 —— 差别只是不再需要那一下。横着握则维持原来的横屏全览。
        displayRotated = deviceHeldUpright
        requestedOrientation = if (displayRotated) {
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
        } else {
            ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        }
        if (::rotationButton.isInitialized) rotationButton.active = displayRotated
        controlPanel.visibility = View.GONE
        remoteToolbar.visibility = View.VISIBLE
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowCompat.getInsetsController(window, window.decorView).apply {
            systemBarsBehavior =
                WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsetsCompat.Type.systemBars())
        }
        remoteRoot.post {
            applyRemoteOverlaySizes()
            applyRemoteLayerRotation()
            // Show the pointer immediately, at the desktop centre, instead of waiting for the first
            // drag to reveal it.
            positionRemoteCursor()
        }
    }

    private fun leaveRemoteMode() {
        remoteModeActive = false
        remoteTouchLayer.clearFocus()
        remoteTouchLayer.isFocusable = false
        displayRotated = false
        remoteCursor.visibility = View.GONE
        touchController?.resetViewport()
        lastRemotePointer = null
        setRemoteMenuExpanded(false)
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT
        remoteToolbar.visibility = View.GONE
        performancePanel.visibility = View.GONE
        controlPanel.visibility = View.VISIBLE
        WindowCompat.getInsetsController(window, window.decorView)
            .show(WindowInsetsCompat.Type.systemBars())
        WindowCompat.setDecorFitsSystemWindows(window, true)
        keyboardVisible = false
        shortcutPanelVisible = false
        if (::onScreenKeyboard.isInitialized) {
            // Order matters: release the keys before hiding, so the user-visible state matches the
            // desktop's. Idempotent, so doing it again after releaseRemoteRenderer() is harmless.
            onScreenKeyboard.releaseModifiers()
            onScreenKeyboard.visibility = View.GONE
        }
        if (::shortcutPanel.isInitialized) shortcutPanel.visibility = View.GONE
        if (::remoteInputPanel.isInitialized) closeSystemInput()
        directTouchController?.cancel()
        directTouchController = null
        // ★ 这里**不**再把 `directInputMode` 复位。
        //
        // 它是"用户选的输入模式"，不是"当前这次会话的临时状态" —— 复位它是原先的做法，但按钮的
        // 高亮留着（`touchModeButton.active` 只在 setDirectInputMode 里改），于是断开重连之后出现
        // 「按钮亮着、实际是触控板、得再点一次」的错位。保留它、并在会话就绪后重新装上去，
        // 才是"用户选过什么就应该一直是什么"。
        // 控制器本身仍然在这里拆掉（会话没了，它也没有可用的 viewport）。
        if (::touchModeButton.isInitialized) touchModeButton.active = directInputMode
    }

    /**
     * 把用户选的输入模式重新装上去。
     *
     * ★ 必须在 `touchController` 存在之后才能调 —— 它是 `ensureRemoteRenderer()` 建的，而
     *   `enterRemoteMode()` 发生在连接**之前**，那时还没有可用 viewport。所以调用点放在
     *   `onStreamHeader`（会话确实已经立起来、几何也知道了）而不是 enterRemoteMode。
     */
    private fun reassertInputMode() {
        if (::touchModeButton.isInitialized) touchModeButton.active = directInputMode
        if (directInputMode) applyDirectInputMode(true)
    }

    private fun setupRemoteInputViews() {
        onScreenKeyboard = OnScreenKeyboardView(this).apply {
            visibility = View.GONE
            onKey = { key -> remoteKeySender?.tap(key) }
            // ★ Modifiers are held keys now, not a locally-built chord: the tap sends a key-down and
            //   the desktop stays in that state until the second tap. That is what makes Ctrl+Shift,
            //   "tap Shift alone", and holding Shift across a mouse drag work — none of which a
            //   one-shot chord can express.
            onModifierDown = { modifier -> remoteKeySender?.keyDown(modifier) }
            onModifierUp = { modifier -> remoteKeySender?.keyUp(modifier) }
            // Both header sliders (key size, area ceiling) can change how tall the keyboard wants to
            // be, so it asks for a re-measure whenever that happens — that is what makes dragging the
            // slider change the area immediately.
            onHeightRequest = { applyRemoteOverlaySizes() }
            onDismiss = { if (keyboardVisible) toggleOnScreenKeyboard() }
        }
        shortcutPanel = ShortcutPanelView(this).apply {
            visibility = View.GONE
            // ★★ Off the UI thread. sendShortcut() now spaces its events (see RemoteKeySender):
            //    a two-key chord occupies ~240 ms, and sleeping on the main thread would block
            //    input and drawing for that long. The events only touch the DataChannel, which is
            //    thread-safe, so a plain worker thread is enough.
            onSend = { shortcut ->
                val sender = remoteKeySender
                if (sender != null) {
                    Thread({ sender.sendShortcut(shortcut) }, "shortcut-send").start()
                }
            }
            onDismiss = { if (shortcutPanelVisible) toggleShortcutPanel() }
            // ★ The panel's sizes work like the keyboard's: one scale, plus a ceiling on how much
            //   screen height it may claim. The panel applies them to itself, and this only persists
            //   the change and re-measures the overlay slot.
            applySettings(shortcutSettingsStore.load())
            onSettingsChanged = { value: ShortcutSettings ->
                runCatching { shortcutSettingsStore.save(value) }
                    .onFailure { reportUiSettingFailure("保存快捷键面板设置", it) }
                applyRemoteOverlaySizes()
            }
        }
        systemInput = EditText(this).apply {
            // ★ This must stay VISIBLE, and that is the whole point.
            //
            // An earlier revision created the field with `visibility = GONE` (correct for the
            // pre-panel layout, where the field was added straight to the root and shown on demand)
            // but nothing ever set it back. Once the field was moved inside `remoteInputPanel`, the
            // panel became the thing that is shown and hidden — and the field stayed GONE for good.
            //
            // A GONE view is never laid out, can never take focus and can never receive IME input, so
            // `requestFocus()` failed silently and the keyboard had no editor to type into. The result
            // was exactly what the user reported and what the host log proved: the panel opened, the
            // user typed, and the desktop received *nothing at all*. The panel's own visibility is the
            // master switch; the field must simply stay visible inside it.
            visibility = View.VISIBLE
            isFocusable = true
            isFocusableInTouchMode = true
            hint = "在此打字，字符直接送到电脑（中文可用）"
            inputType = InputType.TYPE_CLASS_TEXT or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS or
                InputType.TYPE_TEXT_FLAG_MULTI_LINE
            setTextColor(Color.WHITE)
            setHintTextColor(Color.rgb(150, 160, 176))
            textSize = 15f
            setSingleLine(true)
            setPadding(dp(10), 0, dp(10), 0)
            // A visible box, so it is obvious where to tap and type. A transparent field on a dark
            // panel left the user with nothing to aim at.
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(Color.rgb(26, 32, 41))
                setStroke(dp(1), Color.rgb(70, 84, 102))
            }
        }
        remoteInputPanel = buildRemoteInputPanel()
        remoteInputPanel.visibility = View.GONE
        // ★ Character delivery: mirror the field and send only the difference.
        //
        // The field keeps its text — that is both what the user reads and edits, and what keeps the
        // diff honest. Nothing is cleared after a keystroke: clearing made the box impossible to
        // edit, and a `setText` while an IME is composing cancels the composing region, after which
        // the composer re-delivers the same string and a mirror-based diff decides it has already
        // been sent. Leaving the text in place sidesteps both, and because the baseline
        // (`systemInputMirror`) is the field's own visible contents it cannot drift away from what
        // is shown. `SystemInputEcho` strips the invisible keep-alive sentinel before the diff, so
        // that character never becomes remote text either.
        systemInput.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) = Unit
            override fun afterTextChanged(s: Editable?) {
                if (trimmingSystemInput) return
                val fieldText = s?.toString().orEmpty()
                val edit = SystemInputEcho.reconcile(
                    previousVisibleText = systemInputMirror,
                    previousWasKeepAlive = systemInputHoldsSentinel,
                    fieldText = fieldText,
                )
                systemInputHoldsSentinel = SystemInputEcho.isKeepAlive(fieldText)
                if (!edit.delta.isEmpty) {
                    systemInputMirror = edit.text
                    deliverSystemInputDelta(edit.delta)
                    trimSystemInputEcho(edit.text)
                }
                // ★ An empty box is dead for the IME: it would have nothing to delete, so its
                //   Backspace would send no edit at all and the desktop would stop deleting. Put the
                //   invisible sentinel back so the *next* press is again a real text change (which
                //   `reconcile` above turns into exactly one backspace).
                if (fieldText.isEmpty()) restoreSystemInputSentinel()
            }
        })
        // Starting height only. The keyboard reports what it actually needs as soon as it lays out
        // (see `onHeightRequest` below), because how much room it wants is the user's to change.
        remoteRoot.addView(
            onScreenKeyboard,
            bottomWrap(dp(KeyboardSettings.DEFAULT_OVERLAY_HEIGHT_DP_LANDSCAPE)),
        )
        remoteRoot.addView(
            shortcutPanel,
            bottomWrap(dp(SHORTCUT_PANEL_MAX_HEIGHT_DP), widthFraction = SHORTCUT_PANEL_WIDTH_FRACTION),
        )
        remoteRoot.addView(remoteInputPanel, bottomWrap(dp(SYSTEM_INPUT_PANEL_HEIGHT_DP)))
    }

    private fun buildRemoteInputPanel(): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setBackgroundColor(Color.argb(240, 10, 13, 18))
        setPadding(dp(8), dp(6), dp(8), dp(8))
        val header = LinearLayout(this@MainActivity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        header.addView(
            textView(11f, Color.rgb(150, 160, 176)).apply {
                text = "打字到电脑（中文可用 · 可收起）"
            },
            LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f),
        )
        header.addView(
            Button(this@MainActivity).apply {
                text = "收起"
                textSize = 12f
                isAllCaps = false
                setTextColor(Color.rgb(226, 234, 242))
                backgroundTintList = ColorStateList.valueOf(Color.rgb(32, 39, 49))
                minWidth = 0
                minimumWidth = 0
                minHeight = 0
                minimumHeight = 0
                setPadding(dp(10), 0, dp(10), 0)
                setOnClickListener { closeSystemInput() }
            },
            LinearLayout.LayoutParams(dp(64), dp(28)),
        )
        addView(header, LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            LinearLayout.LayoutParams.WRAP_CONTENT,
        ))
        typingStatusView = textView(11f, Color.rgb(150, 160, 176)).apply {
            text = TYPING_STATUS_IDLE
            setPadding(dp(2), dp(4), dp(2), 0)
        }
        addView(
            typingStatusView,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT,
            ),
        )
        addView(
            systemInput,
            LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                dp(38),
            ).apply { topMargin = dp(4) },
        )
    }

    /**
     * Keeps the bottom overlays inside the screen.
     *
     * In landscape the remote picture is the whole screen, so every panel is capped to a fraction of
     * the height. In the portrait viewing mode the picture is letterboxed above and below, so the
     * black bands already give the panels room.
     *
     * The keyboard's own height is **asked for, not computed here**: the keyboard knows its content,
     * which sliders the user has moved and which orientation it is in, and it must never be given
     * more room than it needs — sizing it to a fixed share of the screen is what left an empty band
     * under the keys on a tall tablet.
     */
    private fun applyRemoteOverlaySizes() {
        val screenHeight = remoteRoot.height.takeIf { it > 0 } ?: resources.displayMetrics.heightPixels
        val screenWidth = remoteRoot.width.takeIf { it > 0 } ?: resources.displayMetrics.widthPixels
        setOverlayHeight(onScreenKeyboard, onScreenKeyboard.preferredOverlayHeightPx())
        // ★ Full width, as asked: at 62% the two sliders in the panel's header were squeezed into so
        //   little room that dragging them was fiddly — worst in portrait, where the panel is already
        //   the narrow dimension. It is an overlay the user opened on purpose, so it may as well use
        //   the room it needs.
        setOverlayWidth(shortcutPanel, screenWidth)
        // ★ Height = what the content actually needs, capped by the user's area ceiling — not a fixed
        //   share of the screen. A fixed share left an empty band under three shortcuts on a tall
        //   screen, and clipped the last row on a short one; same fix the keyboard already got.
        setOverlayHeight(shortcutPanel, shortcutPanel.preferredOverlayHeightPx())
        // The column's size may have just changed, so re-apply where the user put it.
        restoreToolbarPosition()
        setOverlayHeight(remoteInputPanel, dp(SYSTEM_INPUT_PANEL_HEIGHT_DP))
        setOverlayWidth(remoteInputPanel, screenWidth)
        // ★ The action list is capped per orientation instead of always running the full height.
        //
        // Portrait gets at most half the screen: the column sits on the narrow edge there, so a
        // full-height strip is a large share of a small screen. Landscape keeps the full right edge
        // it always had. Either way the list scrolls — with the cap in place, scrolling becomes the
        // normal case rather than an exception.
        // ★ "长度" 是**按钮栏生长的那个方向**的尺寸：竖排限高、横排限宽。同一根滑块、两种含义 ——
        //   这也正是为什么不需要两个设置。
        val horizontalBar = actionBarSettings.barHorizontal
        val isPortraitScreen = screenHeight >= screenWidth
        val fullBudget = when {
            // 横排：按钮往右长 ⇒ 上限是**宽度**。
            horizontalBar -> screenWidth - remoteToolbar.headerExtent - dp(24)
            isPortraitScreen -> (screenHeight * PORTRAIT_ACTION_LIST_FRACTION).toInt()
            else -> screenHeight - remoteToolbar.headerExtent - dp(24)
        }
        // ★ 100% 时的行为与以前完全一致（竖屏半屏、横屏整条右边）；调小只会让按钮栏更短。
        val actionBudget = (fullBudget.toLong() * actionBarSettings.lengthPercent / 100L)
            .toInt()
            .coerceAtLeast(dp(ACTION_LIST_MIN_HEIGHT_DP))
        val listParams = remoteToolbar.list.layoutParams
        if (listParams != null) {
            if (horizontalBar) listParams.width = actionBudget else listParams.height = actionBudget
            remoteToolbar.list.layoutParams = listParams
        }
        applyToolbarPlacement(horizontalBar)
    }

    /**
     * 把整条按钮栏放到它该在的角上。
     *
     * ★ 竖排贴**右**边（它是右侧工具条）；横排贴**左**边（菜单在左、按钮往右长）—— 这属于
     *   "排列方式"的一部分，所以跟着朝向一起改。
     */
    private fun applyToolbarPlacement(horizontalBar: Boolean) {
        if (!::remoteToolbar.isInitialized) return
        val params = remoteToolbar.layoutParams as? FrameLayout.LayoutParams ?: return
        val wanted = if (horizontalBar) Gravity.TOP or Gravity.START else Gravity.TOP or Gravity.END
        if (params.gravity != wanted) {
            params.gravity = wanted
            remoteToolbar.layoutParams = params
        }
    }

    private fun setOverlayHeight(view: View, height: Int) {
        val params = view.layoutParams as? FrameLayout.LayoutParams ?: return
        if (params.height == height) return
        params.height = height
        view.layoutParams = params
    }

    private fun setOverlayWidth(view: View, width: Int) {
        val params = view.layoutParams as? FrameLayout.LayoutParams ?: return
        if (params.width == width) return
        params.width = width
        view.layoutParams = params
    }

    /**
     * Bottom-aligned overlay slot.
     *
     * [widthFraction] of 1f means "full width"; anything smaller starts as MATCH_PARENT and is then
     * narrowed by [applyRemoteOverlaySizes], which knows the real screen width.
     */
    private fun bottomWrap(maxHeight: Int, widthFraction: Float = 1f): FrameLayout.LayoutParams =
        FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            maxHeight,
            Gravity.BOTTOM or Gravity.START,
        ).apply { if (widthFraction < 1f) width = 0 }

    private fun toggleOnScreenKeyboard() {
        keyboardVisible = !keyboardVisible
        onScreenKeyboard.visibility = if (keyboardVisible) View.VISIBLE else View.GONE
        if (!keyboardVisible) {
            // Hidden keyboard = no way to release a held modifier by hand, so release it for the user.
            onScreenKeyboard.releaseModifiers()
        } else {
            shortcutPanelVisible = false
            shortcutPanel.visibility = View.GONE
            closeSystemInput()
            applyRemoteOverlaySizes()
        }
        showStatus(
            if (keyboardVisible) {
                "屏幕键盘：点 Ctrl/Shift/Alt/Win 即在电脑端按住，再点一次松开"
            } else {
                "屏幕键盘已收起"
            },
        )
    }

    private fun toggleShortcutPanel() {
        shortcutPanelVisible = !shortcutPanelVisible
        shortcutPanel.visibility = if (shortcutPanelVisible) View.VISIBLE else View.GONE
        if (shortcutPanelVisible) {
            keyboardVisible = false
            if (::onScreenKeyboard.isInitialized) {
                // Swapping the keyboard out has the same problem as hiding it: a modifier held on the
                // desktop becomes unreachable, so it is released here.
                onScreenKeyboard.releaseModifiers()
                onScreenKeyboard.visibility = View.GONE
            }
            closeSystemInput()
            applyRemoteOverlaySizes()
        }
        showStatus(if (shortcutPanelVisible) "快捷键：点按发送，长按删除" else "快捷键已收起")
    }

    /**
     * Applies one [delta] to the desktop.
     *
     * Delivery is reported to the user on purpose. While this could fail silently the feature simply
     * looked "broken", with no way to tell whether the IME, the encoder or the link was at fault — so
     * a failure says so, and a success counts up in the status line.
     */
    private fun deliverSystemInputDelta(delta: TextMirrorDelta.Delta) {
        val sent = session?.sendTextInput(delta.backspaces, delta.text) ?: false
        if (!sent) {
            // Reported inside the panel: the control panel's status line is hidden for the whole
            // remote session, so a failure shown only there was invisible when it mattered.
            typingStatusView.setTextColor(Color.rgb(255, 130, 130))
            typingStatusView.text = "未送达：连接尚未就绪（先连上电脑再打字）"
            return
        }
        typedCharacters += delta.text.length
        typingStatusView.setTextColor(Color.rgb(126, 217, 126))
        typingStatusView.text =
            "已送达 · 退格 ${delta.backspaces} · 文本 ${delta.text.length} 字（本次共 $typedCharacters 字）"
    }

    /**
     * Keeps the local echo from growing without bound.
     *
     * Only the *oldest* characters are dropped, and they are already on the desktop, so forgetting
     * them here costs nothing. The baseline must move with the field, though: otherwise the next diff
     * would read the trim as a deletion and send backspaces for text the desktop is meant to keep.
     * Hiding the change from the watcher is what prevents that.
     *
     * [current] is the **visible** text, so a non-empty echo never carries the sentinel.
     */
    private fun trimSystemInputEcho(current: String) {
        if (current.length <= SYSTEM_INPUT_ECHO_LIMIT) return
        val kept = current.takeLast(SYSTEM_INPUT_ECHO_LIMIT)
        trimmingSystemInput = true
        try {
            systemInput.setText(kept)
            systemInput.setSelection(kept.length)
        } finally {
            trimmingSystemInput = false
        }
        systemInputMirror = kept
        systemInputHoldsSentinel = false
    }

    /**
     * Starts or ends a type-in session: a visually empty field with a baseline that matches it.
     *
     * The two must always be reset **together**. Keeping the field's text while clearing the baseline
     * (or the reverse) makes the first keystroke of the new session look like an enormous edit — a
     * burst of backspaces, or a re-send of everything already typed. The watcher is silenced rather
     * than relying on statement order, because the text being dropped belongs to the *previous*
     * session and is already on the desktop: it must never be read as a deletion.
     *
     * "Visually empty" still means the keep-alive sentinel is present, so the very first Backspace of
     * the new session is forwarded to the desktop instead of being swallowed by an empty editor.
     */
    private fun resetSystemInputSession() {
        systemInputMirror = ""
        // ★ Start empty *and* keep the box alive: the first Backspace after opening the panel must
        //   already be forwarded to the desktop, even though there is nothing visible to delete here.
        restoreSystemInputSentinel()
        if (::typingStatusView.isInitialized) {
            typingStatusView.setTextColor(Color.rgb(150, 160, 176))
            typingStatusView.text = TYPING_STATUS_IDLE
        }
    }

    /**
     * Puts the invisible keep-alive character back into an otherwise empty type-in field.
     *
     * Runs inside [trimmingSystemInput] because this is bookkeeping, not a user edit: the watcher
     * must not turn the insertion into text (or, worse, into another backspace) for the desktop.
     */
    private fun restoreSystemInputSentinel() {
        trimmingSystemInput = true
        try {
            systemInput.setText(SystemInputEcho.fieldText(""))
            systemInput.setSelection(SystemInputEcho.SENTINEL.length)
        } finally {
            trimmingSystemInput = false
        }
        systemInputHoldsSentinel = true
    }

    /**
     * Opens the type-in panel and asks the system IME for the keyboard.
     *
     * Raising the keyboard is fiddly here for two reasons, and both have bitten this screen before:
     *
     *  * the panel is only just being made VISIBLE, so the window has not been laid out and a focus
     *    request in the same frame is routinely ignored — hence the [post] and the retry;
     *  * `showSoftInput(EditText, …)` walks the *view tree* for a window token, and a sub-tree that
     *    has not laid out yet fails that walk even though the window is valid, so the request goes
     *    through the decor view's window token instead — which always exists.
     *
     * [InputMethodManager.toggleSoftInput] is the last resort because it needs no focused view.
     */
    private fun openSystemInput() {
        systemInputVisible = true
        typedCharacters = 0
        resetSystemInputSession()
        remoteInputPanel.visibility = View.VISIBLE
        keyboardVisible = false
        // Same rule as hiding the keyboard: a modifier held on the desktop must not survive a panel
        // swap, or every character typed afterwards arrives as a shortcut.
        onScreenKeyboard.releaseModifiers()
        onScreenKeyboard.visibility = View.GONE
        shortcutPanelVisible = false
        shortcutPanel.visibility = View.GONE
        applyRemoteOverlaySizes()
        applyRemoteLayerRotation()
        val manager = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        remoteInputPanel.post {
            systemInput.requestFocus()
            manager?.restartInput(systemInput)
            raiseSoftInput(manager)
        }
        remoteInputPanel.postDelayed({
            if (systemInputVisible) raiseSoftInput(manager)
        }, SYSTEM_INPUT_IME_RETRY_MS)
        remoteInputPanel.postDelayed({
            if (systemInputVisible && !isSoftInputShowing()) raiseSoftInput(manager)
        }, SYSTEM_INPUT_IME_RETRY_MS * 3)
        showStatus("打字模式：手机输入法输入，字符直接送到电脑；点「收起」结束")
    }

    /**
     * Asks for the soft keyboard, preferring the decor view's window token.
     *
     * See [openSystemInput] for why the decor view is the anchor rather than the focused field.
     */
    private fun raiseSoftInput(manager: InputMethodManager?) {
        val active = manager ?: return
        val decorToken = window?.decorView?.windowToken
        if (decorToken != null) {
            active.showSoftInput(window.decorView, InputMethodManager.SHOW_IMPLICIT)
        }
        // Also ask on behalf of the field, so the IME notices the EditText's input type.
        active.showSoftInput(systemInput, InputMethodManager.SHOW_IMPLICIT)
        if (!isSoftInputShowing()) {
            // Nothing is focused as far as the IME is concerned: flip it on unconditionally.
            active.toggleSoftInput(InputMethodManager.SHOW_IMPLICIT, 0)
        }
    }

    /** Best-effort read of "is a soft keyboard up right now", used only to decide on a fallback. */
    private fun isSoftInputShowing(): Boolean {
        val metrics = resources.displayMetrics
        val rootHeight = remoteRoot.height
        if (rootHeight <= 0) return false
        // A visible IME shrinks the visible frame; compare against the window's real bounds.
        val visible = android.graphics.Rect()
        window?.decorView?.getWindowVisibleDisplayFrame(visible)
        return metrics.heightPixels - visible.bottom > metrics.heightPixels * 0.15f
    }

    /** Closes the type-in panel: hides the IME, drops the local echo and resets the counter. */
    private fun closeSystemInput() {
        val manager = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
        manager?.hideSoftInputFromWindow(systemInput.windowToken, 0)
        systemInput.clearFocus()
        resetSystemInputSession()
        systemInputVisible = false
        typedCharacters = 0
        if (::remoteInputPanel.isInitialized) remoteInputPanel.visibility = View.GONE
        if (remoteModeActive) remoteTouchLayer.requestFocus()
        applyRemoteLayerRotation()
    }

    private fun sendHardwareKey(event: KeyEvent): Boolean {
        val active = session ?: return false
        if (!remoteModeActive || active.isClosed) return false
        return when (event.action) {
            KeyEvent.ACTION_DOWN -> hardwareKeyboard.keyDown(event.keyCode, event.repeatCount)
            KeyEvent.ACTION_UP -> hardwareKeyboard.keyUp(event.keyCode)
            else -> false
        }
    }

    private fun releaseHardwareKeys() {
        hardwareKeyboard.releaseAll()
    }

    private fun releaseSessionKeyboard() {
        releaseHardwareKeys()
        releaseHeldScreenModifiers()
    }


    /**
     * Sends one input event to the session, **and says so when it fails**.
     *
     * ★★ Why this wrapper exists: every call site used to read
     *   `session?.sendInput(input) == true` and then **drop the result on the floor**. A click that
     *   never left the phone therefore looked exactly like a click the host received and ignored —
     *   and that ambiguity is what made "the double click does not work" cost a desktop probe and an
     *   evening to resolve (2026-10-05). The chain turned out to be fine, but nothing in the app
     *   could have said so.
     *
     * Movement is deliberately not logged: it is coalesced and high-rate, and a failure there is
     * self-correcting on the next frame. Buttons, wheel and keys are — a dropped one is invisible
     * to the user.
     */
    private fun sendRemoteInput(input: RemoteInputEvent): Boolean {
        val sent = session?.sendInput(input) == true
        if (!sent && input.type != RemoteInputType.MOUSE_MOVE) {
            app.diagnosticLog.append(
                "input",
                "send FAILED: ${input.type} flags=${input.flags} v1=${input.value1} v2=${input.value2}",
            )
        }
        return sent
    }

    private fun setDirectInputMode(direct: Boolean) {
        directInputMode = direct
        // ★ Persist the choice. The mode is the user's, not the connection's: without this, quitting
        //   and relaunching would silently put a trackpad-mode user back into direct touch (and a
        //   direct-touch user back into trackpad mode, which was the old hard-coded `false`).
        gestureSettingsStore.save(gestureSettingsStore.load().copy(directInput = direct))
        if (::touchModeButton.isInitialized) touchModeButton.active = direct
        applyDirectInputMode(direct)
    }

    private fun applyDirectInputMode(direct: Boolean) {
        val trackpad = touchController
        if (direct) {
            val viewport = trackpad?.viewport ?: return
            val controller = RemoteDirectTouchController(
                view = remoteTouchLayer,
                viewport = viewport,
                send = ::sendRemoteInput,
                onPointerMoved = { x, y -> onLocalPointerMoved(x, y) },
                onRemotePointer = { x, y -> lastRemotePointer = x to y },
                // A one-finger drag now moves the picture, which moves where the overlay pointer
                // belongs on screen. Redraw it locally — a MOUSE_MOVE here would move the real
                // Windows cursor, and the user is not pointing at anything.
                onViewportChanged = { reflectRemotePointerAfterRelayout() },
                initialScrollScale = gestureSettingsStore.load().scrollScale,
                trace = { app.diagnosticLog.append("gesture", it) },
                onTouchDown = { remoteToolbar.collapseLabelsNow() },
            )
            directTouchController = controller
            // The trackpad owns the surface slot, so hand it over through that one API rather than
            // calling setOnTouchListener directly — otherwise the next layout pass would quietly
            // hand the surface back to the trackpad and the direct touch would be "stolen".
            trackpad.setOverrideListener(controller)
            showStatus(
                "触屏模式：轻点=左键，双击=双击，长按=右键，长按拖动=左键拖动，" +
                    "单指拖动=移动画面，双指捏合=缩放，双指拖动=滚轮",
            )
        } else {
            directTouchController?.cancel()
            directTouchController = null
            trackpad?.setOverrideListener(null)
            if (trackpad != null) {
                showStatus("触控板模式：滑动移指针，轻点=左键，双指=滚轮/缩放")
            }
        }
    }

    private fun primaryButton(label: String): Button = Button(this).apply {
        text = label
        textSize = 15f
        isAllCaps = false
        setTextColor(Color.rgb(6, 16, 13))
        backgroundTintList = ColorStateList.valueOf(Color.rgb(73, 220, 175))
        minHeight = dp(52)
    }

    private fun secondaryButton(label: String): Button = Button(this).apply {
        text = label
        textSize = 15f
        isAllCaps = false
        setTextColor(Color.rgb(225, 233, 240))
        backgroundTintList = ColorStateList.valueOf(Color.rgb(37, 46, 57))
        minHeight = dp(52)
    }

    private fun editText(hintText: String, type: Int): EditText = EditText(this).apply {
        hint = hintText
        inputType = type
        setTextColor(Color.WHITE)
        setHintTextColor(Color.rgb(145, 154, 170))
        backgroundTintList = null
        background = StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_focused), inputBackground(Color.rgb(73, 220, 175)))
            addState(intArrayOf(), inputBackground(Color.rgb(78, 89, 104)))
        }
        gravity = Gravity.CENTER_VERTICAL
        setPadding(dp(12), 0, dp(12), 0)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            textCursorDrawable = ColorDrawable(Color.WHITE)
        }
    }

    private fun inputBackground(strokeColor: Int): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(8).toFloat()
        setColor(Color.rgb(28, 34, 43))
        setStroke(dp(1), strokeColor)
    }

    private fun textView(size: Float, color: Int): TextView = TextView(this).apply {
        textSize = size
        setTextColor(color)
    }

    private fun settingColumn(label: String, control: View): LinearLayout = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        addView(textView(12f, Color.rgb(145, 154, 170)).apply { text = label })
        addView(control, LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT,
            dp(52),
        ).apply { topMargin = dp(4) })
    }

    private fun weightedColumn(start: Int = 0): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginStart = dp(start)
        }

    private fun buildNetworkChoices(): LinearLayout {
        fun choice(label: String, saved: Boolean, save: (Boolean) -> Unit) = CheckBox(this).apply {
            text = label
            isChecked = saved
            setTextColor(Color.rgb(225, 232, 240))
            setOnCheckedChangeListener { _, checked -> save(checked) }
        }
        weakNetworkCheck = choice("弱网优先", videoSettingsStore.weakNetwork) {
            videoSettingsStore.weakNetwork = it
        }
        dynamicResolutionCheck = choice("动态分辨率", videoSettingsStore.dynamicResolution) {
            videoSettingsStore.dynamicResolution = it
        }
        renderRateControl()
        return LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(weakNetworkCheck, weightedColumn())
            addView(dynamicResolutionCheck, weightedColumn(start = 8))
        }
    }

    private fun renderRateControl() {
        val fixedQuality = selectedRateControl == VideoRateControl.FIXED_QUALITY
        rateControlButton.text = if (fixedQuality) "固定质量" else "CBR"
        qualityInput.isEnabled = fixedQuality
        qualityInput.alpha = if (fixedQuality) 1f else 0.45f
        if (::weakNetworkCheck.isInitialized && ::dynamicResolutionCheck.isInitialized) {
            for (choice in listOf(weakNetworkCheck, dynamicResolutionCheck)) {
                choice.isEnabled = !fixedQuality
                choice.alpha = if (fixedQuality) 0.45f else 1f
            }
        }
    }

    private fun setPerformanceStatsVisible(visible: Boolean) {
        showPerformanceStats = visible
        // ★ The highlight, not the wording, carries the state now: labels hide themselves after a few
        // seconds, so "隐藏性能"/"性能" would be the one cue the user cannot rely on seeing.
        performanceButton.setLabel(if (visible) "隐藏性能" else "性能")
        performanceButton.active = visible
        performancePanel.visibility = if (visible) View.VISIBLE else View.GONE
        if (!visible) renderPerformanceStats(RtcPerformanceStats())
        session?.setPerformanceStatsEnabled(visible)
        syncHostTelemetrySubscription()
    }

    /**
     * Keeps the Host's telemetry subscription in step with what the overlay is actually showing.
     *
     * ★ The point of the subscription is that the Host does **not** measure the encode time when
     * nobody is displaying it — so this must be called whenever either half of that condition
     * changes: the panel opening or closing, and the "编码耗时" line being switched on or off.
     *
     * Safe at any time: before the Host's generation is known the request is remembered, and with no
     * session it is simply a no-op.
     */
    private fun syncHostTelemetrySubscription() {
        val wanted = showPerformanceStats && performancePanelSettings.showHostEncodeMs
        session?.setEncodeStatsEnabled(wanted)
    }

    /** 让「滚轮速度」按钮始终显示当前档位，这样不用打开选择框也知道现在是多少。 */
    private fun refreshScrollStepButton() {
        val step = gestureSettingsStore.load().scrollStep
        scrollStepButton.setLabel("滚轮 $step")
    }

    /**
     * 选择滚轮步进。
     *
     * 双指长按滚轮的手感取决于「手指拖 1px 滚多少」，这个值因人而异（笔记本触控板偏小、
     * 鼠标滚轮偏大），所以交给用户自己定，而不是写死在代码里。
     */
    /**
     * 选择远端分辨率（让主机把它渲染的桌面换成另一个尺寸）。
     *
     * ★ 只对虚拟屏生效。实体屏的分辨率属于 Windows，流跟着它走；主机在抓实体屏时会回报
     * adjustable=false，这里就只解释原因，不摆出点了必然失败的选项。
     *
     * 列表直接来自主机（驱动自己支持的模式），所以每一项都是主机会接受的 —— 这是把
     * 「用户要的分辨率驱动压根没有」这类无声失败挡在外面的地方。
     */
    private fun showResolutionPicker() {
        val active = session ?: return
        val modes = displayModes
        // ★★ 这里以前调 showStatus()，而那行文字挂在 controlPanel 上 —— 远程会话里
        // controlPanel 是 GONE，所以提示**一个字都看不见**，用户看到的就是
        // 「按钮亮了一下，什么都没发生」。会话中唯一一定可见的反馈是弹窗
        // （滚轮速度选择器就是这个形式），所以不可用的两种情况都改用弹窗。
        if (modes == null) {
            // Either the host is older than 0.7.30 or the report has not arrived yet; both look
            // the same from here, so say what is known instead of guessing.
            infoDialog(
                "远端分辨率",
                "还没收到主机的分辨率列表。\n\n" +
                    "这份列表由主机提供，需要主机 0.7.30 及以上。",
            )
            return
        }
        if (!modes.adjustable || modes.sizes.isEmpty()) {
            // ★ 把主机上报的原始信息一起显示：下次再遇到"没反应"，
            //   一眼就能分清是"主机说不可调"还是"客户端没收到"。
            infoDialog(
                "远端分辨率",
                "当前没有可调的虚拟屏。\n\n" +
                    "分辨率只能改虚拟屏；主机此刻抓的是实体屏，它的分辨率由 Windows 决定。\n\n" +
                    "主机上报：可选 ${modes.sizes.size} 项，" +
                    "当前 ${modes.currentWidth}×${modes.currentHeight}",
            )
            return
        }
        val current = modes.currentWidth to modes.currentHeight
        val checked = modes.sizes.indexOf(current).coerceAtLeast(0)
        // ★ 先声明，供列表项的回调使用（回调在 dialog 建好之前就已挂在子视图上）。
        var dialog: AlertDialog? = null
        // ★★ 刻意**不用** AlertDialog.setSingleChoiceItems()：远程会话是沉浸式横屏，
        // 它渲染出来的列表**看不见** —— 弹窗只剩标题和说明，一个选项都没有
        // （用户实测：host 那时明明上报了 6 项）。自绘一组 RadioButton 完全可控：
        // 颜色、间距都用本文件自己的常量，不依赖系统列表布局。
        val group = RadioGroup(this).apply { orientation = RadioGroup.VERTICAL }
        modes.sizes.forEachIndexed { index, (width, height) ->
            group.addView(
                RadioButton(this).apply {
                    id = View.generateViewId()
                    // 记下序号而不是靠位置反查 —— 同一项永远是同一项。
                    tag = index
                    text = if (width == modes.currentWidth && height == modes.currentHeight) {
                        "$width × $height（当前）"
                    } else {
                        "$width × $height"
                    }
                    textSize = 15f
                    // 横屏下对话框给列表的高度有限，多留一点上下内边距让每一行更好点。
                    setPadding(dp(4), dp(12), dp(4), dp(12))
                    setTextColor(Color.rgb(226, 234, 242))
                    // 恰好一项选中，用来标出"当前"。
                    isChecked = index == checked
                    // ★★ 点选即提交、即关闭 —— 刻意不再依赖对话框底部的按钮栏：
                    // 横屏时可用高度本来就小，自定义区一大就会把按钮栏整个挤出屏幕
                    // （实测：6 个选项看得见，却找不到「应用」按钮，用户无从提交）。
                    // 返回键 / 点弹窗外部仍可取消，所以不会误改。
                    setOnClickListener {
                        dialog?.dismiss()
                        if (session !== active || displayModes != modes) return@setOnClickListener
                        if (width == modes.currentWidth && height == modes.currentHeight) {
                            return@setOnClickListener
                        }
                        val sent = session?.sendInput(
                            RemoteInputEvent(
                                type = RemoteInputType.SET_DISPLAY_RESOLUTION,
                                value1 = width,
                                value2 = height,
                            ),
                        ) == true
                        // 成功时不提示：画面很快会换尺寸，那本身就是反馈。
                        if (!sent) {
                            infoDialog("远端分辨率", "请求没能发出去，请检查连接后重试。")
                        }
                    }
                },
                RadioGroup.LayoutParams(
                    RadioGroup.LayoutParams.MATCH_PARENT,
                    RadioGroup.LayoutParams.WRAP_CONTENT,
                ),
            )
        }
        // ★★ 列表高度自适应，**不写死任何像素** —— 要适配的屏幕差别很大：
        //   横屏手机的可用高度只有一小截，平板/折叠屏展开后高得多，密度也各不相同。
        //
        //   做法：把高度规格从"不限"改成"最多 listLimitPx"（AT_MOST），然后交给
        //   对话框自己去量。于是 ——
        //     内容少 → 按内容撑高，弹窗就矮；
        //     内容多 → 到上限为止，内部滚动。
        //   这样按钮栏永远有位置（之前写死 280dp，横屏下把它整个挤出了屏幕）。
        //
        //   上限用 configuration.screenHeightDp 的比例：它是 dp 且**已排除系统栏**，
        //   比 displayMetrics.heightPixels（px，且可能含被状态栏盖住的区域）可靠。
        val screenHeightDp = resources.configuration.screenHeightDp
        val listLimitDp = (screenHeightDp * 0.45f).toInt().coerceAtLeast(96)
        val listLimitPx = (listLimitDp * resources.displayMetrics.density).toInt()
        val scroll = object : ScrollView(this) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                super.onMeasure(
                    widthMeasureSpec,
                    MeasureSpec.makeMeasureSpec(listLimitPx, MeasureSpec.AT_MOST),
                )
            }
        }.apply {
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
            addView(group)
        }
        dialog = AlertDialog.Builder(this)
            .setTitle("远端分辨率")
            // ★ 把主机上报的原始值一起显示：万一还有问题，用户一句话就能定位
            //   是"主机没给"还是"给了但显示不出来"。
            .setMessage(
                "点一下即可切换（主机上报 ${modes.sizes.size} 项，" +
                    "当前 ${modes.currentWidth}×${modes.currentHeight}）",
            )
            .setView(scroll)
            // 只留一个关闭按钮：提交靠点列表项。这样即使按钮栏再被高度问题挤掉，
            // 功能也照样可用 —— 不再把唯一的提交入口押在它身上。
            .setNegativeButton("关闭", null)
            .create()
        screenDialog = dialog
        dialog.setOnDismissListener { if (screenDialog === dialog) screenDialog = null }
        dialog.show()
    }

    /** 会话中一定看得见的提示（showStatus 的 statusView 在远程模式下是 GONE）。 */
    private fun infoDialog(title: String, message: String) {
        AlertDialog.Builder(this)
            .setTitle(title)
            .setMessage(message)
            .setPositiveButton("知道了", null)
            .show()
    }

    /**
     * 选择要让主机抓取哪一块屏。
     *
     * ★ 回传的是**设备实例 ID**（`PCI\VEN_10DE&…`、`Root\Parsec\VDA`），不是下标：
     * `\\.\DISPLAYnn` 和 DXGI 下标都会在拓扑一变（开关显示器、虚拟屏启停）时指到别的屏，
     * 只有设备身份是稳定的。主机每次收到都会重新解析成"当前"的下标。
     *
     * 与分辨率面板同构：自绘 RadioGroup（`setSingleChoiceItems` 在沉浸式横屏渲染不出列表）、
     * 列表高度按屏高比例封顶（不写死像素，适配横屏手机 / 平板 / 折叠屏 / 各种密度）、
     * **点选即提交**（不把唯一的提交入口放在会被布局挤掉的按钮栏上）。
     */
    private fun showDisplayPicker() {
        val active = session ?: return
        val targets = displays.targets
        val modes = displayModes
        val virtualRequestHint = when {
            modes == null -> "还没收到主机的虚拟屏能力，暂不能从手机开启。"
            !modes.virtualRequestable -> "主机未声明可从手机开启虚拟屏。"
            else -> null
        }
        if (targets == null) {
            infoDialog(
                "远程屏幕",
                listOfNotNull("本次连接还没有收到主机的屏幕列表。", virtualRequestHint).joinToString("\n"),
            )
            return
        }
        if (targets.targets.isEmpty()) {
            infoDialog(
                "远程屏幕",
                listOfNotNull("主机当前没有可抓取的屏幕。", virtualRequestHint).joinToString("\n"),
            )
            return
        }
        var dialog: AlertDialog? = null
        val group = RadioGroup(this).apply { orientation = RadioGroup.VERTICAL }
        // ★★ 0.7.31: "开启虚拟屏"入口 —— 只在它**有意义**的时候出现，三个条件缺一不可：
        //   virtualRequestable —— 主机认识这个请求（0.8.9+）。★ 旧主机会因为不认识的
        //     input type **结束会话**，所以这一条是"掉线"与"什么都不发生"之间的分界，
        //     不能靠"大概支持吧"猜过去。
        //   physicalPresent    —— 主机此刻有实体屏。没有实体屏时虚拟屏要么已经在服务、
        //     要么主机的策略自己会开，按了是空转（用户 2026-09-30 的选择：隐藏）。
        //   !adjustable        —— 虚拟屏现在没在服务。它要是在服务，下面列表里就有它，
        //     直接选它即可，这个入口反而是多余的。
        val offerVirtualDisplay = displays.canOpenVirtual
        val openVirtualButton = if (offerVirtualDisplay) {
            secondaryButton("开启虚拟屏并切过去").apply {
                setOnClickListener {
                    dialog?.dismiss()
                    if (session !== active || !displays.canOpenVirtual) return@setOnClickListener
                    val sent = active.sendRequestVirtualDisplay(true)
                    // ★ 这里必须用 toast()：这一刻用户多半正盯着"没有的画面"，而
                    //   showStatus() 在远程会话里是不可见的（铁律 58）。一句确认比静默强。
                    toast(
                        if (sent) {
                            "已请求主机开启虚拟屏，画面几秒后切过来"
                        } else {
                            "请求没能发出去，请检查连接后重试"
                        },
                    )
                }
            }
        } else {
            null
        }
        targets.targets.forEach { target ->
            group.addView(
                RadioButton(this).apply {
                    id = View.generateViewId()
                    text = buildString {
                        append(target.description.ifEmpty { target.instanceId })
                        append('\n')
                        append(target.width).append(" × ").append(target.height)
                        if (target.current) append("（当前）")
                    }
                    textSize = 14f
                    setPadding(dp(4), dp(12), dp(4), dp(12))
                    setTextColor(Color.rgb(226, 234, 242))
                    isChecked = target.current
                    setOnClickListener {
                        dialog?.dismiss()
                        // 点当前那块屏等于什么都没做（主机也会这么答复）。
                        if (target.current) return@setOnClickListener
                        if (session !== active || displays.targets != targets) return@setOnClickListener
                        val sent = active.sendSelectDisplay(target.instanceId)
                        // 成功不提示：画面自己会换过来，那才是反馈。
                        if (!sent) {
                            infoDialog("远程屏幕", "请求没能发出去，请检查连接后重试。")
                        }
                    }
                },
                RadioGroup.LayoutParams(
                    RadioGroup.LayoutParams.MATCH_PARENT,
                    RadioGroup.LayoutParams.WRAP_CONTENT,
                ),
            )
        }
        val screenHeightDp = resources.configuration.screenHeightDp
        val listLimitDp = (screenHeightDp * 0.45f).toInt().coerceAtLeast(96)
        val listLimitPx = (listLimitDp * resources.displayMetrics.density).toInt()
        val scroll = object : ScrollView(this) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                super.onMeasure(
                    widthMeasureSpec,
                    MeasureSpec.makeMeasureSpec(listLimitPx, MeasureSpec.AT_MOST),
                )
            }
        }.apply {
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
            // ★ 那个入口按钮**放进滚动区里**，而不是塞进 RadioGroup：RadioGroup 是单选容器，
            //   把一个"动作"混进选项列表会让选中态失去意义。两者在同一个垂直 LinearLayout 里
            //   上下排列，看起来仍是一体的。
            addView(
                LinearLayout(this@MainActivity).apply {
                    orientation = LinearLayout.VERTICAL
                    if (openVirtualButton != null) {
                        addView(
                            openVirtualButton,
                            LinearLayout.LayoutParams(
                                LinearLayout.LayoutParams.MATCH_PARENT,
                                LinearLayout.LayoutParams.WRAP_CONTENT,
                            ),
                        )
                    }
                    addView(
                        group,
                        LinearLayout.LayoutParams(
                            LinearLayout.LayoutParams.MATCH_PARENT,
                            LinearLayout.LayoutParams.WRAP_CONTENT,
                        ),
                    )
                },
            )
        }
        dialog = AlertDialog.Builder(this)
            .setTitle("远程屏幕")
            .setMessage(
                listOfNotNull(
                    "主机上报 ${targets.targets.size} 块屏，点一下即可切换。",
                    if (offerVirtualDisplay) "可请求主机开启虚拟屏并切过去。" else virtualRequestHint,
                ).joinToString("\n"),
            )
            .setView(scroll)
            .setNegativeButton("关闭", null)
            .create()
        screenDialog = dialog
        dialog.setOnDismissListener { if (screenDialog === dialog) screenDialog = null }
        dialog.show()
    }

    /**
     * 「剪贴板」面板：电脑上最近复制过的文本（host 0.8.15+，最多 50 条 / 10 MB）。
     *
     * 交互是用户 2026-10-23 定的两条：
     *  * **点一条 = 整条复制到手机剪贴板**；
     *  * **长按 = 进入可选中文本的编辑框**，可以只复制其中一段。
     *
     * ★ 打开面板才订阅（[RtcSession.setClipboardHistoryEnabled]）：不看的时候主机不该为每一次
     *   复制发一条消息。关闭时退订，但列表留在 [clipboardHistory] 里，再次打开先显示旧列表，
     *   新列表到了再整体替换。
     *
     * ★ 主机支持与否只认 [DisplayModes.clipboardHistory]：旧主机对不认识的 input type 是
     *   **结束会话**，所以没看到这一位时连"空面板"都不该显示成"没有历史"。
     */
    private fun showClipboardHistory() {
        val modes = displayModes
        if (modes == null || !modes.clipboardHistory) {
            infoDialog(
                "电脑剪贴板",
                "这台主机还不能提供剪贴板历史。\n\n" +
                    "需要 host 0.8.15 及以上版本；旧版仍会同步当前剪贴板，但没有“最近多条”列表。",
            )
            return
        }
        val active = session ?: return
        var dialog: AlertDialog? = null
        val list = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(4), dp(4), dp(4), dp(4))
        }
        val emptyView = textView(13f, Color.rgb(150, 160, 176)).apply {
            text = "正在向电脑请求最近复制的文本…"
            setPadding(dp(8), dp(16), dp(8), dp(16))
        }
        val summary = textView(12f, Color.rgb(150, 160, 176)).apply {
            setPadding(dp(8), 0, dp(8), dp(6))
        }
        val content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(summary, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT,
            ))
            addView(emptyView, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT,
            ))
            addView(list, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT,
            ))
        }
        val screenHeightDp = resources.configuration.screenHeightDp
        val listLimitPx = (screenHeightDp * 0.5f).toInt()
            .coerceAtLeast(120) * resources.displayMetrics.density
        val scroll = object : ScrollView(this) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                super.onMeasure(
                    widthMeasureSpec,
                    MeasureSpec.makeMeasureSpec(listLimitPx.toInt(), MeasureSpec.AT_MOST),
                )
            }
        }.apply {
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
            addView(content)
        }

        /**
         * Rebuilds the rows from [clipboardHistory]. Called on open and on every new list, so the
         * dialog never shows a mix of old and new entries.
         */
        fun render() {
            list.removeAllViews()
            val history = clipboardHistory
            val entries = history?.entries.orEmpty()
            emptyView.visibility = if (entries.isEmpty()) View.VISIBLE else View.GONE
            emptyView.text = if (entries.isEmpty()) {
                "电脑上还没有复制过文本，或历史文件尚未产生记录。"
            } else {
                ""
            }
            summary.text = if (entries.isEmpty()) {
                "最多保留最近 50 条 / 10 MB；点一条复制整条，长按可选择其中一部分"
            } else {
                "共 ${entries.size} 条 · 点一条复制整条，长按可选择其中一部分"
            }
            entries.forEach { entry ->
                list.addView(
                    textView(13f, Color.rgb(226, 234, 242)).apply {
                        text = buildString {
                            append(describeClipboardEntry(entry.text))
                            append('\n')
                            append(relativeClipboardTime(entry.timestampMs))
                            append(" · ")
                            append(entry.text.length)
                            append(" 字")
                        }
                        setPadding(dp(10), dp(10), dp(10), dp(10))
                        background = inputBackground(Color.rgb(52, 62, 78))
                        isClickable = true
                        isLongClickable = true
                        // Tap = copy the whole entry. The user's decision (2026-10-23): one tap
                        // must be enough for the common "paste this on the phone" case.
                        setOnClickListener {
                            copyTextToPhone(entry.text, "整条已复制到手机剪贴板")
                        }
                        setOnLongClickListener {
                            showClipboardEntryEditor(entry.text)
                            true
                        }
                    },
                    LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT,
                    ).apply { bottomMargin = dp(6) },
                )
            }
        }

        dialog = AlertDialog.Builder(this)
            .setTitle("电脑剪贴板")
            .setView(scroll)
            .setNegativeButton("关闭", null)
            .create()
        clipboardHistoryDialog = dialog
        dialog.setOnDismissListener {
            if (clipboardHistoryDialog !== dialog) return@setOnDismissListener
            clipboardHistoryDialog = null
            clipboardHistoryRenderer = null
            // 关闭面板只退订实时列表；主机仍继续保留剪贴板历史。
            if (session === active) active.setClipboardHistoryEnabled(false)
        }
        dialog.show()
        render()
        clipboardHistoryRenderer = ::render
        active.setClipboardHistoryEnabled(true)
    }

    /** Set while the clipboard dialog is open; invoked by [onClipboardHistory] after a new list. */
    private var clipboardHistoryRenderer: (() -> Unit)? = null

    /** One-line preview: newlines collapse so the row height stays predictable. */
    private fun describeClipboardEntry(text: String): String {
        val flat = text.replace('\r', ' ').replace('\n', ' ')
        return if (flat.length <= 80) flat else flat.take(80) + "…"
    }

    /** "刚刚 / N 分钟前 / N 小时前 / N 天前" from the Host's wall-clock timestamp. */
    private fun relativeClipboardTime(timestampMs: Long): String {
        if (timestampMs <= 0) return "时间未知"
        val elapsed = System.currentTimeMillis() - timestampMs
        return when {
            elapsed < 60_000 -> "刚刚"
            elapsed < 3_600_000 -> "${elapsed / 60_000} 分钟前"
            elapsed < 86_400_000 -> "${elapsed / 3_600_000} 小时前"
            else -> "${elapsed / 86_400_000} 天前"
        }
    }

    /** Puts [text] on the phone's clipboard and tells the user, using a Toast (see 铁律 58). */
    private fun copyTextToPhone(text: String, message: String) {
        runCatching {
            val clipboard = getSystemService(CLIPBOARD_SERVICE) as android.content.ClipboardManager
            clipboard.setPrimaryClip(ClipData.newPlainText("remoe clipboard", text))
        }.onSuccess {
            toast(message)
        }.onFailure {
            toast("复制失败：${it.message ?: it.javaClass.simpleName}")
        }
    }

    /**
     * Long-press editor: the entry as selectable text plus a "copy selection" button.
     *
     * ★ `textIsSelectable` rather than a custom selection UI: Android already provides the handles,
     * and the user asked for exactly this ("长按进入可选中文本的编辑框"). The field is read-only in
     * practice (no keyboard is raised for it) so it cannot be mistaken for the type-in panel.
     */
    private fun showClipboardEntryEditor(text: String) {
        // ★ 每次新建：条目可能很长（最大 1 MiB），复用同一个 EditText 会把上一段文本留在
        //   选区状态里，长按选择时容易复制错内容。
        val field = EditText(this).apply {
            setText(text)
            setSelection(0)
            textSize = 13f
            setTextColor(Color.rgb(226, 234, 242))
            setBackground(inputBackground(Color.rgb(70, 84, 102)))
            setPadding(dp(10), dp(8), dp(10), dp(8))
            isSingleLine = false
            isFocusable = true
            isFocusableInTouchMode = true
            // ★ TextView has no `isTextSelectable` property setter in Kotlin; only this method.
            setTextIsSelectable(true)
            inputType = InputType.TYPE_CLASS_TEXT or
                InputType.TYPE_TEXT_FLAG_MULTI_LINE or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        }
        val scroll = ScrollView(this).apply {
            addView(field, ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                dp(220),
            ))
        }
        val builder = AlertDialog.Builder(this)
            .setTitle("选择要复制的文本")
            .setView(scroll)
            .setNegativeButton("关闭", null)
            .setPositiveButton("复制选中") { _, _ ->
                val start = field.selectionStart
                val end = field.selectionEnd
                val selected = if (start >= 0 && end > start) {
                    field.text.substring(start, end)
                } else {
                    field.text.toString()
                }
                if (selected.isEmpty()) {
                    toast("没有选中文本，也没有可复制的整条内容")
                } else {
                    copyTextToPhone(selected, "已复制 ${selected.length} 字")
                }
            }
        clipboardEditor = builder.show().also { editor ->
            editor.setOnDismissListener { if (clipboardEditor === editor) clipboardEditor = null }
        }
    }

    /**
     * 「编解码」面板：主机支持什么、本机能不能解，以及"下次连接用哪个"。
     *
     * 与「分辨率」「屏幕」两块面板同构 —— 自绘 `RadioGroup`（`setSingleChoiceItems` 在沉浸式横屏
     * 渲染不出列表）、列表高度按屏高比例封顶（不写死像素，适配横屏手机 / 平板 / 折叠屏）、
     * **点选即提交**（不把唯一的提交入口押在会被布局挤掉的按钮栏上）。
     *
     * ★ 这里选的是**下一次连接**用的 codec：它进了 SDP 与之后的每一个包，中途换需要重新协商，
     *   所以保存之后提示"重连生效"，而不是假装当前会话会立刻变。
     */
    private fun showCodecPicker() {
        val support = codecSupport
        if (support == null) {
            infoDialog(
                "编解码",
                "还没收到主机的编解码列表。\n\n这份列表由主机 0.8.0 及以上提供；" +
                    "较老的 host 只会用双方都能解的默认编解码，不需要选择。",
            )
            return
        }
        val currentMask = videoSettingsStore.loadCodecMask()
        var dialog: AlertDialog? = null
        val group = RadioGroup(this).apply { orientation = RadioGroup.VERTICAL }

        val allBits = top.ozaoza.remoe.protocol.Protocol.ALL_CODEC_BITS
        val supportedText = support.entries.filter { it.supported }
            .joinToString(" / ") { it.codec.name + if (it.hardware) "·硬件" else "" }
            .ifEmpty { "（无）" }

        // 「自动」= 不设限，让主机在交集里按 AV1 > H265 > H264 挑；这也是默认值。
        group.addView(
            codecChoice(
                label = "自动（推荐）",
                detail = buildString {
                    append("主机支持：").append(supportedText)
                    support.automatic?.let { append("\n将使用 ").append(it.name) }
                },
                checked = currentMask == allBits,
                selectable = true,
            ) {
                dialog?.dismiss()
                applyCodecChoice(allBits, support)
            },
        )

        top.ozaoza.remoe.protocol.VideoCodec.entries.forEach { codec ->
            val hostEntry = support.entries.firstOrNull { it.codec == codec }
            val hostOk = hostEntry?.supported == true
            val deviceOk = deviceHasDecoder(codec)
            val usable = hostOk && deviceOk
            val suffix = when {
                !hostOk -> " · 主机不能编"
                !deviceOk -> " · 本机不能解"
                hostEntry?.hardware == true -> " · 硬件加速"
                else -> ""
            }
            group.addView(
                codecChoice(
                    label = codec.name + suffix,
                    detail = when {
                        !hostOk -> "主机没有可用的 ${codec.name} 编码器"
                        !deviceOk -> "本机没有 ${codec.name} 解码器，选了只会黑屏"
                        else -> "双方都可用 · 选择后重连生效"
                    },
                    checked = currentMask == codec.codecBit,
                    selectable = usable,
                ) {
                    dialog?.dismiss()
                    applyCodecChoice(codec.codecBit, support)
                },
            )
        }

        val screenHeightDp = resources.configuration.screenHeightDp
        val listLimitDp = (screenHeightDp * 0.45f).toInt().coerceAtLeast(96)
        val listLimitPx = (listLimitDp * resources.displayMetrics.density).toInt()
        val scroll = object : ScrollView(this) {
            override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
                super.onMeasure(
                    widthMeasureSpec,
                    MeasureSpec.makeMeasureSpec(listLimitPx, MeasureSpec.AT_MOST),
                )
            }
        }.apply {
            isVerticalScrollBarEnabled = true
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
            addView(group)
        }
        dialog = AlertDialog.Builder(this)
            .setTitle("编解码")
            .setMessage("点一下即选 · 改的是下一次连接用的格式")
            .setView(scroll)
            .setNegativeButton("关闭", null)
            .create()
        dialog.show()
    }

    /** One picker row: the label line, with its explanation underneath. */
    private fun codecChoice(
        label: String,
        detail: String,
        checked: Boolean,
        selectable: Boolean,
        onClick: () -> Unit,
    ): RadioButton = RadioButton(this).apply {
        id = View.generateViewId()
        text = "$label\n$detail"
        textSize = 14f
        setPadding(dp(4), dp(12), dp(4), dp(12))
        setTextColor(Color.rgb(226, 234, 242))
        isChecked = checked
        // ★ Unusable options stay on the list but cannot be picked: "H265 · 本机不能解" tells the
        // user something a silently shorter list would not.
        isEnabled = selectable
        setOnClickListener { if (selectable) onClick() }
    }

    /** Saves the choice and says when it applies — the running session cannot switch codec. */
    private fun applyCodecChoice(
        mask: Int,
        support: top.ozaoza.remoe.protocol.CodecSupport,
    ) {
        videoSettingsStore.saveCodecMask(mask)
        val what = if (mask == top.ozaoza.remoe.protocol.Protocol.ALL_CODEC_BITS) {
            "自动（${support.automatic?.name ?: "主机默认"}）"
        } else {
            top.ozaoza.remoe.protocol.VideoCodec.fromBit(mask)?.name ?: "自定义"
        }
        // 不假装当前会话会变：格式已经进了 SDP 和每一个包，中途换要重新协商。
        infoDialog("编解码已设为 $what", "断开后重新连接即可生效。")
    }

    /**
     * Whether Android itself has a decoder for [codec].
     *
     * MediaCodec-level, and deliberately so: it answers "is the silicon there", which is what the
     * user can act on. Whether libwebrtc would actually take that decoder is a narrower question,
     * reported separately by the 编解码探测 readout.
     */
    private fun deviceHasDecoder(codec: top.ozaoza.remoe.protocol.VideoCodec): Boolean {
        val mime = when (codec) {
            top.ozaoza.remoe.protocol.VideoCodec.AV1 -> "video/av01"
            top.ozaoza.remoe.protocol.VideoCodec.H265 -> "video/hevc"
            top.ozaoza.remoe.protocol.VideoCodec.H264 -> "video/avc"
        }
        return android.media.MediaCodecList(android.media.MediaCodecList.ALL_CODECS)
            .codecInfos.any { info ->
                !info.isEncoder && info.supportedTypes.any { it.equals(mime, ignoreCase = true) }
            }
    }

    private fun showScrollStepPicker() {
        val current = gestureSettingsStore.load().scrollStep
        val labels = GestureSettings.SCROLL_STEPS
            .map { GestureSettings.label(it) }
            .toTypedArray()
        val checked = GestureSettings.SCROLL_STEPS.indexOf(current).coerceAtLeast(0)
        AlertDialog.Builder(this)
            .setTitle("滚轮速度（双指长按后拖动）")
            .setSingleChoiceItems(labels, checked) { dialog, which ->
                val step = GestureSettings.SCROLL_STEPS[which]
                // ★★ Must go through `copy`, not a fresh `GestureSettings(scrollStep = step)`:
                //   the store persists **both** fields, so constructing a new one would quietly reset
                //   the input mode back to its default every time the wheel speed was changed — a
                //   stored "trackpad" would silently become "direct touch" (2026-10-05, caught while
                //   adding `directInput` to the same data class).
                gestureSettingsStore.save(gestureSettingsStore.load().copy(scrollStep = step))
                applyScrollStep(step)
                refreshScrollStepButton()
                dialog.dismiss()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    /** 把新的步进立刻推给两个手势引擎（正在进行的会话也能马上生效）。 */
    private fun applyScrollStep(step: Int) {
        val scale = step.toFloat()
        touchController?.setScrollScale(scale)
        directTouchController?.scrollScale = scale
        showStatus("滚轮速度已设为 $step（双指长按震动后拖动即可滚动）")
    }

    private fun setRemoteMenuExpanded(expanded: Boolean) {
        remoteMenuExpanded = expanded
        // The bar owns the icons, the labels and the two idle timers; MainActivity only remembers the
        // flag so enter/leaveRemoteMode can put it back to the closed state.
        remoteToolbar.setExpanded(expanded)
    }

    /**
     * Rebuilds the performance overlay.
     *
     * Laid out as a grid that fills the width: the readings are short and there are up to seven of
     * them, so a single column used a sliver of the screen and wasted the whole top band — which is
     * exactly what the user asked to fix. Landscape gets three columns; portrait two, because a phone
     * held upright is narrow enough that three would wrap.
     *
     * Rebuilt rather than updated in place because *which rows exist* is itself a setting: the user
     * chooses the lines in the settings panel, so the shape changes, not just the numbers.
     */
    /**
     * Rebuilds the performance overlay.
     *
     * A grid that fills the width: the readings are short and there are up to six of them, so a
     * single column used a sliver of the screen and wasted the whole top band. Landscape gets three
     * columns; portrait two, because a phone held upright is narrow enough that three would wrap.
     *
     * ★ The gaps follow [PerformancePanelSettings.fontScale] instead of a fixed dp: text and spacing
     * have to scale together, or a larger font with the same gutters makes the columns run together.
     *
     * Rebuilt rather than updated in place because *which rows exist* is itself a setting — the user
     * chooses the lines in the settings panel, so the shape changes, not just the numbers.
     */
    private fun renderPerformanceStats(stats: RtcPerformanceStats) {
        lastPerformanceStats = stats
        if (!::performancePanel.isInitialized) return
        // ★★ 这里以前**没有兜底**：渲染一旦抛异常，**日志里一个字都没有**，界面停在上一帧，
        //    而用户看到的是"某几项不显示" —— 他报的"几何三项勾了却不显示"很可能就是这个形态。
        //    兜住异常并把它本身记下来，比继续猜便宜得多（铁律 129：查不到必须自己说话）。
        try {
            buildPerformancePanel(stats)
        } catch (error: Throwable) {
            app.diagnosticLog.append(
                "panel",
                "render failed: ${error.javaClass.simpleName}: ${error.message}",
            )
        }
    }

    /** [renderPerformanceStats] 的正体；异常由调用方兜住并记进日志。 */
    private fun buildPerformancePanel(stats: RtcPerformanceStats) {
        performancePanel.removeAllViews()

        val settings = performancePanelSettings
        val fontScale = settings.fontScale
        performancePanel.setBackgroundColor(
            if (settings.showBackground) PANEL_BACKGROUND else Color.TRANSPARENT,
        )
        // ★ Padding and gap both scale with the font, and are kept deliberately small: this panel
        //   sits *on* the picture, so its height is picture the user loses. The main lever for that
        //   is the column count (see readoutColumns) — padding and gaps just must not add to it.
        val paddingH = dp((PANEL_PADDING_H_DP * fontScale).roundToInt())
        val paddingV = dp((PANEL_PADDING_V_DP * fontScale).roundToInt())
        performancePanel.setPadding(paddingH, paddingV, paddingH, paddingV)

        val readings = mutableListOf<Pair<String, String>>()
        if (settings.showFps) {
            readings += "解码 FPS" to String.format(Locale.US, "%.1f", stats.fps)
        }
        if (settings.showBitrate) {
            readings += "接收码率" to String.format(Locale.US, "%.1f Mbps", stats.bitrateMbps)
        }
        if (settings.showDataRate) {
            readings += "实际网速" to String.format(Locale.US, "%.1f KB/s", stats.dataRateKBps)
        }
        if (settings.showLoss) {
            readings += "丢帧事件" to (if (stats.hdr10) "—" else stats.lossEvents.toString())
        }
        if (settings.showCodec) {
            readings += "编码格式" to stats.codec.ifEmpty { "—" }
        }
        if (settings.showDecodeMs) {
            readings += "解码耗时" to (if (stats.hdr10) "—" else String.format(Locale.US, "%.1f ms", stats.decodeMs))
        }
        if (settings.showHostEncodeMs) {
            // "—" rather than "0.0 ms": no value means the Host did not report one (older than 0.8.7,
            // or we are not subscribed), which is a different statement from "it took no time".
            readings += "编码耗时" to (
                stats.encodeMs?.let { String.format(Locale.US, "%.1f ms", it) } ?: "—"
                )
        }

        // 细节行：每一项**各取自己需要的数据**。
        //
        // ★★ 以前这三行整块包在 `touchController?.viewport?.let { ... }` 里，于是只要视口还没就绪
        //    （渲染器未建、或画面还没测量），**三项会一起消失** —— 用户报的"勾了却不显示"就是这个。
        //    而这三种数据来源本来就不同：桌面尺寸来自 StreamHeader、指针来自本地记录、只有
        //    窗口/缩放才真的需要视口。取不到就写 "—"，让"缺哪一项"自己看得见。
        val details = mutableListOf<String>()
        val viewport = touchController?.viewport
        if (settings.showGeometrySize) {
            val desktop = lastStreamHeader?.let { "${it.width}×${it.height}" } ?: "—"
            val window = viewport?.let {
                "${it.requiredSurfaceWidth()}×${it.requiredSurfaceHeight()}"
            } ?: "—"
            details += "桌面 $desktop   窗口 $window"
        }
        if (settings.showGeometryView) {
            details += if (viewport != null) {
                String.format(
                    Locale.US,
                    "缩放 %s %s   竖屏 %s",
                    viewport.zoomLabel,
                    if (viewport.isPortraitBox) "竖盒" else "横盒",
                    if (viewport.isPortraitBox) "是" else "否",
                )
            } else {
                "缩放 —   竖屏 —"
            }
        }
        if (settings.showGeometryPointer) {
            details += "指针 ${pointerLabel()} → 屏幕 ${cursorLabel()}"
        }

        // ★ 三个几何开关都关着时，面板上原来一声不吭 —— 用户会直接当成"勾了不显示"。
        //   把状态写出来，一眼就能区分"没勾"和"勾了却没渲染出来"（后者才是 bug）。
        //   注意：开关一旦打开，上面那段必然产出内容（取不到就写 "—"），所以 details 为空
        //   等价于"三项全关"，这条提示不会误报。
        if (details.isEmpty()) {
            details += "几何信息三项都关着（在开始界面的「设置」里打开）"
        }

        if (readings.isEmpty() && details.isEmpty()) {
            performancePanel.addView(
                textView(11f * fontScale, Color.rgb(150, 162, 178)).apply {
                    text = "所有显示项都已关闭（在开始界面的「设置」里打开）"
                },
            )
            return
        }

        // ── 排版：量出最宽的一项当统一列宽，列数由可用宽度决定 ────────────────────────────
        //
        // ★★ 用户的原话："自动识别各项目字体大小和项目各自最大的文字内容占比…如果有的项目字多，
        //   则下方的项目以字长的项目作为排列的项目宽度边界，不需要写死固定的项目间宽度和列数"。
        //   落实成三步：
        //     ① 用**实际字体**量每个项目的自然宽度（标签宽与数值宽取大者）；
        //     ② 取**所有项目里最宽的那个**当统一列宽 —— 于是"字最多的那一项"自动成为列宽边界，
        //        所有列对齐；
        //     ③ 列数 = 可用宽度 ÷ (列宽 + 用户设的间距)，**不写死**。
        val gap = panelGapPx()
        val cellPadding = dp((READOUT_CELL_PADDING_DP * fontScale).roundToInt())
        val columnWidth = if (readings.isEmpty()) 0 else {
            readings.maxOf { (label, value) ->
                maxOf(
                    textWidthPx(label, READOUT_LABEL_SP * fontScale, monospace = false),
                    // ★★ 用**样本**量数值宽度，不用当前值（2026-09-30，用户："列数会根据每次渲染的
                    //   数字长度直接改变列数，而不是提前预留好位置"）。真实数值每帧都在变长变短，
                    //   拿它当列宽会让列数逐帧抖动、面板宽度与行数一起跳。
                    //   ⇒ 数字部分换成固定长度、**单位保留**，于是列宽与当前值无关（见
                    //     [readoutWidthSample]）。数值真的更长时由 value 的自动缩字号兜住。
                    textWidthPx(readoutWidthSample(value), READOUT_VALUE_SP * fontScale, monospace = true),
                ).roundToInt() + cellPadding * 2
            }
        }
        val outerMargin = dp((PANEL_OUTER_MARGIN_DP * 2).roundToInt())
        // ★★★ 列数的基准**只能是"画面有多宽"，绝不能用面板自己的宽度**。
        //
        //   面板宽度现在是 WRAP_CONTENT（由列数决定）⇒ 拿它去算列数就是**自反馈**：
        //     第 1 帧：面板还没有宽度 ⇒ 用屏宽算出 N 列 ⇒ 面板宽 = N 列宽
        //     第 2 帧：拿 N 列宽当"可用宽度" ⇒ 又算出 N 列 —— 看着稳定，
        //             **但只要某一帧因任何原因算成 2 列（例如首帧屏宽没就绪、退回了一个小值），
        //             面板宽就变成 2 列宽 ⇒ 之后永远只放得下 2 列 ⇒ 锁死。**
        //   2026-09-30 早用户报的"面板宽度不是尽可能多排满列数"正是这个锁死；
        //   而列数一少行数就多、内容跟着变高，还会撞上高度上限把细节行挤掉
        //   —— 同一根因，"三项几何又消失了"也是它。
        //
        //   ⇒ 基准固定成 root 的实际宽度（画面所占的那块），再退 displayMetrics。
        //     ★ 不让 displayMetrics 优先：**分屏**下它报的是整屏宽（平板 3040），
        //       列数会算多、内容横向溢出被裁。
        val availableWidth = (if (::remoteRoot.isInitialized && remoteRoot.width > 0) {
            remoteRoot.width
        } else {
            resources.displayMetrics.widthPixels
        }) - outerMargin
        val available = availableWidth - paddingH * 2
        val byWidth = if (columnWidth <= 0) {
            1
        } else {
            ((available + gap) / (columnWidth + gap)).coerceAtLeast(1)
        }

        // ★★ 列数还要受**高度**约束，不能只按宽度算。
        //
        // 只按宽度算的话，窄屏（或大字体）可能只得到 1 列 ⇒ 面板变成一条长条 ⇒ 顶到屏幕外，
        // 下面几行就再也看不到了 —— 用户报的"三行几何打勾了不显示"正是这么来的：
        // 它们被加进去了，只是在屏幕下方。这里再算一个"至少要几列才塞得进上限高度"，两者取大。
        val scaledDensity = resources.displayMetrics.scaledDensity
        val rowHeight = (READOUT_LABEL_SP * fontScale * scaledDensity).roundToInt() +
            (READOUT_VALUE_SP * fontScale * scaledDensity).roundToInt()
        val detailHeight = (DETAIL_SP * fontScale * scaledDensity).roundToInt()
        val maxPanelHeight =
            (resources.displayMetrics.heightPixels * PANEL_MAX_SCREEN_FRACTION).toInt()
        val forDetails = details.size * (detailHeight + gap)
        val forRows = (maxPanelHeight - paddingV * 2 - forDetails).coerceAtLeast(rowHeight)
        val maxRows = (forRows / (rowHeight + gap).coerceAtLeast(1)).coerceAtLeast(1)
        val byHeight = if (readings.isEmpty()) {
            1
        } else {
            (readings.size + maxRows - 1) / maxRows
        }
        val columns = maxOf(byWidth, byHeight).coerceAtLeast(1)

        var index = 0
        while (index < readings.size) {
            val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            for (column in 0 until columns) {
                if (index < readings.size) {
                    val (label, value) = readings[index]
                    row.addView(
                        readoutView(label, value, fontScale),
                        fixedCell(columnWidth, if (column > 0) gap else 0),
                    )
                    index++
                } else {
                    // A fixed-width empty cell, so a short final row keeps the same column positions
                    // as the rows above instead of shifting everything left.
                    row.addView(View(this), fixedCell(columnWidth, if (column > 0) gap else 0))
                }
            }
            performancePanel.addView(
                row,
                matchWrap(top = if (performancePanel.childCount == 0) 0 else gap),
            )
        }

        for (line in details) {
            performancePanel.addView(
                textView(DETAIL_SP * fontScale, Color.rgb(170, 182, 200)).apply {
                    typeface = Typeface.MONOSPACE
                    text = line
                },
                matchWrap(top = if (performancePanel.childCount == 0) 0 else gap),
            )
        }
        // Put the panel back where the user left it (no-op until they have dragged it once).
        restorePerformancePanelPosition()
        verifyPerformancePanelSize()
    }

    /** One reading: a small dim label over a monospaced value. */
    private fun readoutView(label: String, value: String, fontScale: Float): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(
                textView(READOUT_LABEL_SP * fontScale, Color.rgb(150, 162, 178))
                    .apply { text = label },
            )
            addView(textView(READOUT_VALUE_SP * fontScale, Color.WHITE).apply {
                text = value
                typeface = Typeface.MONOSPACE
                // ★★ 列宽是**按样本预留**的（见 [readoutWidthSample]），所以数值真的更长时
                //   不许撑宽列 —— 改成**缩小字号**把它塞进预留宽度里（用户要求：
                //   "要不数字变长时不改变项目预设字体长度，而是缩放字体让它能完整在预设项目的
                //    宽度上面显示"）。
                //   ★ 下限取设计字号的 60%，再低就看不清了；真到极限就靠 `isSingleLine`
                //     截断（比换行撑高整块面板好）。
                isSingleLine = true
                setAutoSizeTextTypeUniformWithConfiguration(
                    (READOUT_VALUE_SP * fontScale * VALUE_SHRINK_FLOOR).roundToInt().coerceAtLeast(1),
                    (READOUT_VALUE_SP * fontScale).roundToInt().coerceAtLeast(1),
                    1,
                    android.util.TypedValue.COMPLEX_UNIT_SP,
                )
            })
        }

    /**
     * A **fixed-width** grid cell, with [leadGap] px of lead-in for every column after the first.
     *
     * Fixed rather than weighted on purpose: the columns are sized by the widest reading, so they
     * must not stretch to fill the row — otherwise a row with fewer cells would space itself
     * differently from the row above, which is the ragged look the user objected to.
     */
    private fun fixedCell(width: Int, leadGap: Int): LinearLayout.LayoutParams =
        LinearLayout.LayoutParams(width, LinearLayout.LayoutParams.WRAP_CONTENT).apply {
            if (leadGap > 0) marginStart = leadGap
        }

    /** Measuring brushes — one per typeface, so measured widths match drawn ones. */
    private val readoutLabelPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val readoutValuePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.MONOSPACE
    }

    // ── 面板拖动 + 靠边吸附（性能面板与按钮栏共用） ─────────────────────────────────────────

    /**
     * 长按 [handle] 之后，把 [target] 拖到屏幕任意位置；松手靠边吸附。
     *
     * ★ 长按判定用**时钟懒判定**（在 `MOVE` 里看已经过去多久），不设定时器 —— 与手势引擎同一套路：
     *   定时器要在每条退出路径上取消，漏一次就会让面板在之后某次无关的触摸上自己开始拖动；
     *   读时钟不会失步。
     * ★ `DOWN` 一律返回 true：这两个都是用户主动打开的覆盖层，底下没有值得把触摸转交出去的东西，
     *   而且只有认领了手势，`MOVE` 才会来。
     * ★ 一份实现给两个面板用，是因为吸附与持久化的语义完全一样 —— 复制一份迟早会各自漂移。
     */
    private fun installDragToMove(handle: View, target: View, onDropped: () -> Unit) {
        // ★ 用户要求"按住的瞬间就能拖"，所以**不用** ViewConfiguration.scaledTouchSlop（那是
        //   给滚动容器区分"点击/滑动"用的，约 24px，拖动上显得像"要拖一段才生效"）。
        //   这里只要手指真的动了就进入拖动；2dp 只是为了挡掉按下去时的手抖，
        //   不移动的那一下仍然按"点击"处理（见 UP 分支的 performClick）。
        val startThreshold = dp(2).toFloat()
        var downRawX = 0f
        var downRawY = 0f
        var startX = 0f
        var startY = 0f
        var dragging = false
        handle.setOnTouchListener { _, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downRawX = event.rawX
                    downRawY = event.rawY
                    startX = target.x
                    startY = target.y
                    dragging = false
                    // ★ 按下即"占位"：暂停归位，否则第一次移动之前就会被拉回保存的位置。
                    draggingOverlay = target
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downRawX
                    val dy = event.rawY - downRawY
                    if (!dragging) {
                        // ★★ 只要**移动超过 2dp** 就开始拖，不再等"按住够久"（用户要求：
                        //   "按住拖动即触发，而不是长按后再拖动" / "要在按住的瞬间触发"）。
                        if (hypot(dx, dy) <= startThreshold) {
                            return@setOnTouchListener true
                        }
                        dragging = true
                        // ★ 拖动真正开始的那一刻给一次**震动反馈**：没有这一下，手指按住后
                        //   无法判断"到底拿起来没有"，看起来就像"拖了但没反应"。
                        //   ★★ `FLAG_IGNORE_GLOBAL_SETTING` 是关键：不加它，系统里那个
                        //   "全局触觉反馈"开关一关（或某些 ROM 默认关），这一下就**静默失效** ——
                        //   用户实测"拖动没震动，但按钮排序有震动（那个是系统拖放框架发的）"。
                        @Suppress("DEPRECATION")
                        handle.performHapticFeedback(
                            HapticFeedbackConstants.LONG_PRESS,
                            HapticFeedbackConstants.FLAG_IGNORE_GLOBAL_SETTING,
                        )
                    }
                    val maxX = (remoteRoot.width - target.width).coerceAtLeast(0).toFloat()
                    val maxY = (remoteRoot.height - target.height).coerceAtLeast(0).toFloat()
                    // ★ 用 translation 移动（语义正确：不改布局，只改绘制偏移）。
                    target.x = (startX + dx).coerceIn(0f, maxX)
                    target.y = (startY + dy).coerceIn(0f, maxY)
                    // ★★ 再把**父容器**也显式标脏：真机上出现过"手指在动、按钮栏纹丝不动"。
                    //   `setX()` 自带的一次 invalidate 在这条层级里不够（旧位置与新位置是两个矩形，
                    //   父只重绘一个的话看起来就跟没动一样）。
                    target.invalidate()
                    (target.parent as? View)?.invalidate()
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    // ★ 先解闸：`snapToNearestEdge` / `onDropped` 都要正常写位置。
                    draggingOverlay = null
                    if (dragging) {
                        snapToNearestEdge(target)
                        onDropped()
                    } else if (event.actionMasked == MotionEvent.ACTION_UP) {
                        // ★ 没有拖动 ⇒ 这是一次"点击"，必须还给 OnClickListener。
                        //   因为 DOWN/UP 都被我们消费掉了（不消费就收不到 MOVE），View 不会再
                        //   自动 performClick —— 少了这一句，症状就是"长按能拖动，点一下毫无反应"。
                        handle.performClick()
                    }
                    dragging = false
                    true
                }
                else -> false
            }
        }
    }

    /**
     * 松手后贴到最近的边；离得远就停在原地。
     *
     * ★ 那个阈值就是"放中间可悬停"能成立的原因 —— 无条件吸附会让拖到中间的面板每次都滑回边上。
     */
    private fun snapToNearestEdge(target: View) {
        if (!::remoteRoot.isInitialized) return
        val rootW = remoteRoot.width
        val rootH = remoteRoot.height
        val w = target.width
        val h = target.height
        if (rootW <= 0 || rootH <= 0 || w <= 0 || h <= 0) return
        val margin = dp(PANEL_SNAP_MARGIN_DP).toFloat()
        val threshold = dp(PANEL_SNAP_THRESHOLD_DP).toFloat()
        var x = target.x
        var y = target.y
        if (x < threshold) x = margin else if (x + w > rootW - threshold) x = rootW - w - margin
        if (y < threshold) y = margin else if (y + h > rootH - threshold) y = rootH - h - margin
        target.x = x
        target.y = y
    }

    /** 当前位置，表示成"可移动范围的占比"，供持久化。 */
    private fun positionFractionOf(target: View): Pair<Float, Float>? {
        if (!::remoteRoot.isInitialized) return null
        val spanX = (remoteRoot.width - target.width).coerceAtLeast(1)
        val spanY = (remoteRoot.height - target.height).coerceAtLeast(1)
        return (target.x / spanX).coerceIn(0f, 1f) to (target.y / spanY).coerceIn(0f, 1f)
    }

    /**
     * 按占比还原位置。
     *
     * ★ 占比而不是像素：换屏、转向、面板尺寸变化之后，同一个占比会落在同一个相对位置；
     *   像素值会让面板跑到屏幕外。
     */
    private fun applyPositionFraction(target: View, fx: Float, fy: Float) {
        if (!::remoteRoot.isInitialized) return
        val rootW = remoteRoot.width
        val rootH = remoteRoot.height
        if (rootW <= 0 || rootH <= 0) return
        target.x = fx * (rootW - target.width).coerceAtLeast(0)
        target.y = fy * (rootH - target.height).coerceAtLeast(0)
    }

    /**
     * 性能面板的拖动：**交给根容器做**，而不是给面板装触摸监听。
     *
     * ★ 面板自己一收触摸，它盖住的按钮栏与远程桌面就都按不到了（用户报的正是这个：
     *   "性能面板覆盖按钮栏时，按不到按钮栏"）。根容器能在"长按成立"之后**中途接管**手势 ——
     *   这是唯一能同时满足"平时不挡"与"按住能拖"的做法（见 [LongPressDragRoot]）。
     */
    private fun installPerformancePanelDrag() {
        if (!::remoteRoot.isInitialized) return
        remoteRoot.dragTarget = performancePanel
        // ★ 长按成立、开始拖的那一刻 → 暂停"归位"，否则面板每帧都会被拉回保存的位置。
        remoteRoot.onDragStarted = { draggingOverlay = performancePanel }
        remoteRoot.onDragFinished = {
            draggingOverlay = null
            snapToNearestEdge(performancePanel)
            positionFractionOf(performancePanel)?.let { (fx, fy) ->
                applyPerformancePanelSettings(
                    performancePanelSettings.copy(positionXFraction = fx, positionYFraction = fy),
                )
            }
        }
    }

    /** 按钮栏：抓手是它的菜单按钮（面板里的按钮长按已经是"调顺序"）。 */
    private fun installToolbarDrag() {
        installDragToMove(remoteToolbar.dragHandle, remoteToolbar) {
            positionFractionOf(remoteToolbar)?.let { (fx, fy) ->
                applyActionBarSettings(
                    actionBarSettings.copy(positionXFraction = fx, positionYFraction = fy),
                )
            }
        }
    }

    /** 每帧渲染后把性能面板放回用户放的位置（没拖过就是默认角）。 */
    private fun restorePerformancePanelPosition() {
        // ★ 拖动中不归位：这个方法每帧渲染都会被调到，一旦把面板拉回保存的位置，
        //   拖动就"纹丝不动"了（见 [draggingOverlay]）。
        if (draggingOverlay === performancePanel) return
        val fx = performancePanelSettings.positionXFraction ?: return
        val fy = performancePanelSettings.positionYFraction ?: return
        applyPositionFraction(performancePanel, fx, fy)
    }

    /** 按钮栏同理；在会话尺寸确定之后调用。 */
    private fun restoreToolbarPosition() {
        // ★ 同上 —— 而且这一条正是用户报"第一次拖动跟手、之后每次直接跳到目标位置"的根因：
        //   第一次 fraction 还是 null（方法提前 return），所以跟手；第一次松手保存之后，
        //   之后每次拖动都被这里按回原位。
        if (draggingOverlay === remoteToolbar) return
        val fx = actionBarSettings.positionXFraction ?: return
        val fy = actionBarSettings.positionYFraction ?: return
        applyPositionFraction(remoteToolbar, fx, fy)
    }
    /**
     * 量一下性能面板的**实际**尺寸，并把"内容本来需要多高"一起记进日志。
     *
     * ★ 这里**不再改布局参数**。0.7.20 的"超限就把 `layoutParams.height` 写死成上限"
     *   制造了一个比它要修的问题更糟的状态：**一次**超限之后，面板就**永久**占着整块上限高度
     *   —— 真机日志 `panel overlay 1196x1680 root 1280x2800 children 5` 正是它造成的
     *   （1680 恰好等于 2800 × 0.6，而 5 个子 view 实际只需要约 430px）
     *   ⇒ 用户看到"性能面板占满整屏、下面一大片空背景"。
     *   封顶现在由 [CappedLinearLayout] 在**测量**里做：内容要多高给多高，只是不超过上限。
     *
     * ★ 顺手记下这组数字（外层尺寸 / 内容尺寸 / 内容自然高度 / 生效上限 / 基准），
     *   它们能一句话回答"这个面板为什么这么大" —— 从"读代码猜"改成"让程序自证"。
     */
    private fun verifyPerformancePanelSize() {
        performancePanel.post {
            if (!::performancePanel.isInitialized || !::remoteRoot.isInitialized) return@post
            val height = performancePanel.height
            if (height <= 0) return@post
            val line = "overlay ${performancePanel.width}x$height root " +
                "${remoteRoot.width}x${remoteRoot.height} children ${performancePanel.childCount} " +
                "natural=${performancePanel.naturalHeight} cap=${performancePanel.maxHeightPx} " +
                "base=${performancePanel.screenHeightPx} " +
                // ★ "被上限截断了吗"必须一眼可见：`true` 说明**内容比允许的还大**（内容侧的问题），
                //   `false` 而面板仍大则说明上限本身算错了。两种修法完全不同。
                "clamped=${performancePanel.naturalHeight > performancePanel.maxHeightPx}"
            // 只在尺寸变化时记一行，免得每秒刷屏。
            if (line == lastPanelSizeLogged) return@post
            lastPanelSizeLogged = line
            app.diagnosticLog.append("panel", line)
        }
    }

    private fun panelGapPx(): Int = dp(performancePanelSettings.gapDp)

    /**
     * Width of [text] at [sp] in the typeface it will actually be drawn with.
     *
     * ★ `scaledDensity`, not `density`: the sizes are in sp, and measuring with `density` would
     * under-size every column for anyone who has enlarged their system font.
     * ★ Two brushes, because the label and the value use different typefaces — measuring both with
     * one of them would produce a column width that does not match what gets drawn.
     */
    private fun textWidthPx(text: String, sp: Float, monospace: Boolean): Float {
        val paint = if (monospace) readoutValuePaint else readoutLabelPaint
        paint.textSize = sp * resources.displayMetrics.scaledDensity
        return paint.measureText(text)
    }

    // ★ There used to be a `readoutColumns()` here that derived the column count from the font size
    //   against a hardcoded minimum cell width. It is gone: the column width is now measured from the
    //   actual text (see renderPerformanceStats), which is both what the user asked for and one fewer
    //   magic number to keep in step with the drawing code.

    // ★ There used to be an `isPortraitScreen()` here, used to pick 2 columns in portrait and 3 in
    // landscape. It is gone: the count now follows the measured column width (see
    // renderPerformanceStats), which is what the user asked for and one fewer place that has to know
    // the view geometry.

    private fun pointerLabel(): String =
        lastRemotePointer?.let { "${it.first},${it.second}" } ?: "—"

    private fun cursorLabel(): String =
        lastCursorPixel?.let { String.format(Locale.US, "%.0f,%.0f", it.first, it.second) } ?: "—"

    /**
     * ★ 0.7.34: 本机指点（手指／手柄）移动 —— 记下时刻，然后照旧把光标画到那里。
     *
     * ★ 为什么要记时刻：开启「虚拟光标跟随真实光标位置」之后，主机上报的位置会与"刚刚还在
     *   动的手指"抢同一支光标。用户 2026-09-30 选的语义是**触摸时切回跟手指**（保住零延迟
     *   的手感），而这个时刻就是那个判断的依据 —— 见 [onCursorState] 与 [localPointerHoldMillis]。
     */
    private fun onLocalPointerMoved(x: Float, y: Float) {
        lastLocalPointerAt = android.os.SystemClock.elapsedRealtime()
        positionRemoteCursor(x, y)
    }

    /**
     * ★★★ 0.7.34: 主机上报的系统光标位置 —— 让虚拟光标画在**真实光标所在的地方**。
     *
     * 坐标是归一化到捕获输出的 0..65535，与 [positionRemoteCursorFromRemote] 要的格式一致
     * ⇒ 这里不需要任何新的几何换算，走的还是触摸那条 viewport（两套几何永不可能对不上）。
     *
     * ★ 三条早退，各有各的理由：
     *   - `!insideOutput`：光标不在被捕获的那块屏上。画它等于把一个不存在的位置指给用户。
     *   - `!visible`：主机把光标藏起来了（全屏视频之类）。**保持不动**，而不是跟着消失 ——
     *     这个浮层是"点击会落在哪"的预示，不是系统光标的替身。
     *   - 最近在指点：手指刚还在动 ⇒ 跟手指。这是用户明确选的语义，也是保住手感的关键。
     */
    override fun onCursorState(state: top.ozaoza.remoe.protocol.CursorState) = postUi {
        if (!state.insideOutput || !state.visible) return@postUi
        if (!virtualCursorFollowsSystem) return@postUi
        val sinceLocalPointer = android.os.SystemClock.elapsedRealtime() - lastLocalPointerAt
        if (sinceLocalPointer < localPointerHoldMillis) return@postUi
        // Reproject the last accepted desktop point, not the last tap before system follow.
        if (touchController?.hasOverride == true) lastRemotePointer = state.x to state.y
        positionRemoteCursorFromRemote(state.x, state.y)
    }

    private fun positionRemoteCursor(x: Float, y: Float) {
        // Coordinates arrive already expressed in remoteRoot's frame (the controller carries them
        // across the touch layer's own rotation), and remoteCursor is a direct child of remoteRoot,
        // so they can be assigned as-is.
        remoteCursor.translationX = x - dp(3)
        remoteCursor.translationY = y - dp(2)
        lastCursorPixel = x to y
        // ★ 0.7.33: 走同一个判据 —— 关掉虚拟光标之后，不能让"指针动了一下"把它又显示出来。
        applyRemoteCursorVisibility()
    }

    /**
     * Places the overlay cursor from a **remote** (normalised 0..65535) position.
     *
     * The inverse of what the touch controllers do when a finger moves: they resolve a screen point
     * to a remote pair, this maps the pair back to a screen point. Both go through the same
     * `RemoteViewportController`, so the overlay and the hit-test can never use two different
     * geometries. Used when the picture is re-fitted (rotation) and the pointer has to be re-drawn
     * without any finger moving.
     */
    private fun positionRemoteCursorFromRemote(remoteX: Int, remoteY: Int) {
        val viewport = touchController?.viewport ?: return
        viewport.viewCoordinates(remoteX, remoteY) { x, y ->
            positionRemoteCursor(x, y)
        }
    }

    private fun matchWrap(top: Int = 0): LinearLayout.LayoutParams = LinearLayout.LayoutParams(
        LinearLayout.LayoutParams.MATCH_PARENT,
        LinearLayout.LayoutParams.WRAP_CONTENT,
    ).apply { topMargin = dp(top) }

    /**
     * 开始跟踪"用户是怎么拿设备的"，只为一个用途：连接那一刻决定初始横/竖屏。
     *
     * 传感器在整个 Activity 生命周期内只注册一次。`SENSOR_DELAY_NORMAL` 足够 —— 我们只需要
     * 连接时的那一个结论，不需要连续的高频采样。
     */
    private fun startOrientationTracking() {
        val manager = getSystemService(SensorManager::class.java) ?: return
        sensorManager = manager
        // 优先重力传感器（已滤掉线性加速度）；没有的机型退回加速度计，判据同一个。
        gravitySensor = manager.getDefaultSensor(Sensor.TYPE_GRAVITY)
            ?: manager.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)
            ?: return
        manager.registerListener(gravityListener, gravitySensor, SensorManager.SENSOR_DELAY_NORMAL)
    }

    /**
     * 取消"待重试的恢复"。
     *
     * 用一句"代数"标记而不是 `removeCallbacks(runnable)`：恢复的重试是**一次性闭包**
     * （它带着那次请求的参数），没法用一个固定 runnable 引用去撤 —— 换个写法很容易漏掉一条。
     */
    private fun cancelPendingResumeRetries() {
        resumeRetryGeneration.incrementAndGet()
        manualInvitePending = false
        replacementOwner.clear()
        cancelManagedTakeover()
    }

    /**
     * 在远程会话里也能被看见的提示。
     *
     * ★ `showStatus()` 写的是挂在 `controlPanel` 上的那个 `TextView`，而远程会话里
     *   `controlPanel` 是 `GONE` —— 铁律 58 在这里的具体形态。Toast 不受它影响。
     */
    private fun toast(message: String) {
        runCatching { android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_SHORT).show() }
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    private companion object {
        const val BACKGROUND_SUSPEND_AFTER_MS = 45_000L
        // The on-screen keyboard's size is *not* configured here any more. It knows its own content,
        // the user's two sliders and the current orientation, and reports what it needs through
        // `preferredOverlayHeightPx()`; the knobs live in `KeyboardSettings`.

        /**
         * The performance overlay's backing — or transparent, when the user turns the mask off.
         *
         * Translucent rather than opaque on purpose: the overlay sits *over* the desktop, and an
         * opaque band would hide the top of the picture completely.
         */
        val PANEL_BACKGROUND = Color.argb(210, 8, 11, 16)

        /** Overlay padding at 100% font scale. Deliberately small — see `renderPerformanceStats`. */
        const val PANEL_PADDING_H_DP = 6f
        const val PANEL_PADDING_V_DP = 4f

        /** The overlay's margin inside the root. Fixed, not scaled: it is the caller's layout. */
        const val PANEL_OUTER_MARGIN_DP = 12f

        /**
         * 读数格的字号。
         *
         * ★★ **测量与绘制必须共用这一组值** —— 排版是"先量最宽的一项当列宽"，如果量的时候用一套
         * 字号、画的时候用另一套，列宽就是错的（同一族问题见归档铁律 110）。
         */
        const val READOUT_LABEL_SP = 10f
        const val READOUT_VALUE_SP = 15f

        /** 格子内部左右各留一点，免得文字贴着相邻格。 */
        const val READOUT_CELL_PADDING_DP = 2f

        /** 细节行（几何/指针那句）的字号，与绘制共用。 */
        const val DETAIL_SP = 11f

        /**
     * 性能面板最多占多少屏高。
     *
     * ★ 它盖在画面上，超过这个比例就既看不清画面、也把自己的下半截顶到屏幕外去
     *   （用户报的"三行几何看不到"就是这个：它们被加进去了，只是在屏幕下方）。
     *   `renderPerformanceStats` 会拿它反推"至少要几列"，所以面板能自己压在这个上限内。
     *
     * ★★ 2026-09-30 从 **0.6 收紧到 0.4**：用户在两台设备（手机竖屏 1280×2800、平板分屏
     *   1519×1904）上都报"面板占半屏"。0.6 时面板恰好顶到上限就是六成屏高 ——
     *   对一块**盖在画面上**的读数面板来说太高了。正常内容（2 行读数 + 3 行细节，
     *   平板 density≈2 时约 230px = 屏高 12%）远用不到 0.4，所以收紧不会裁掉正常内容；
     *   而一旦 `natural` 超过它，日志里的 `clamped=true` 会立刻把"内容异常大"这件事暴露出来。
     */
        const val PANEL_MAX_SCREEN_FRACTION = 0.4f

        /**
         * 读数数值可以缩到的字号下限（相对设计字号）。
         *
         * ★ 列宽是**按样本预留**的（见 `readoutWidthSample`），所以数值变长时靠**缩字号**塞进去，
         *   而不是撑宽列。60% 是"还能看清"与"尽量不截断"之间的取舍。
         */
        const val VALUE_SHRINK_FLOOR = 0.6f

        /**
         * 面板长按拖动所需的时长。
         *
         * ★ 现在**不在 MainActivity 里用了** —— 面板的拖动判定改由 `LongPressDragRoot`
         *   自己做（它有自己的 `HOLD_MILLIS`，并在长按成立时给一次震动反馈，
         *   正是用户要的"长按容器区域要有反馈"）。原来这里的一份是给"按钮栏"的拖动用的，
         *   而按钮栏已改成**按住即拖**（见 [installDragToMove]），不再需要等待时长。
         *   ⇒ 保留常量只为留个出处参考；真正生效的是 `LongPressDragRoot.HOLD_MILLIS`。
         */
        const val PANEL_DRAG_HOLD_MS = 350L

        /** Snap to an edge only within this distance of it — beyond that the panel stays put. */
        const val PANEL_SNAP_THRESHOLD_DP = 56

        /** Margin left against a screen edge after snapping. */
        const val PANEL_SNAP_MARGIN_DP = 12

        /** Never let the action column shrink below a couple of rows, whatever the percentage says. */
        const val ACTION_LIST_MIN_HEIGHT_DP = 80

        /**
         * Width of the shortcut panel, as a share of the screen.
         *
         * The **height** is deliberately not a fraction any more: it is the content's own height
         * capped by the user's area ceiling (`ShortcutPanelView.preferredOverlayHeightPx`). A fixed
         * height share is what left an empty band under three shortcuts on a tall screen, and what
         * clipped the last row on a short one.
         */
        const val SHORTCUT_PANEL_WIDTH_FRACTION = 0.62f

        /**
         * How much of the screen the remote action list may cover in **portrait**.
         *
         * Half, as asked for: the column sits on the narrow edge, so a full-height strip is a big
         * share of a small screen. Landscape keeps the full right edge — there the screen is wide, the
         * strip is a sliver of it, and the extra rows are worth more than the pixels.
         */
        const val PORTRAIT_ACTION_LIST_FRACTION = 0.5f

        // InviteRetryWindow owns the per-request backoff and the long release budget.

        /** 日志 / Toast 里区分"邀请是谁要的"。 */
        const val TAG_MANUAL = "connect"
        const val TAG_RESUME = "resume"


        /**
         * 连上之后多久还没收到第一帧，就判定"起不来"并重建整条管线。
         *
         * 正常连接 1~2 秒就有首帧，8 秒是很大的余量 —— 宁可晚一点救，也不要误伤一个正常的慢连接。
         */
        const val FIRST_FRAME_WATCHDOG_MS = 8_000L

        /**
         * 用户想连着时，会话失败后自动重连的最大次数。
         *
         * ★★ 2026-09-29 从 2 提到 6，理由是一次"预算不匹配"的实测：
         *   `resumeConnectionNow` 每失败一次就 +1，而每一次失败最快的来源是
         *   [FIRST_FRAME_WATCHDOG_MS]（8 秒）。原值 2 ⇒ **16 秒就把额度用光**，
         *   然后 `finishFailedSession` 收摊。可服务端那边（占用未释放、ICE 还没恢复）
         *   是按**几十秒**这个量级自愈的 —— 客户端在对方还没缓过来时就先放弃了。
         *   ⇒ 额度必须与"对方大概多久能好"对齐，而不是拍脑袋选一个小数字。
         *
         * 6 × 8 秒 ≈ 48 秒，仍能在 host 真没开时停下来（不会无限重连）。
         * ★ 收到第一帧就清零（见 `remoteVideoSink`），所以"连通过一次"之后额度是满的。
         */
        const val MAX_AUTO_RESUME_ATTEMPTS = 6

        /**
         * 有会话、但这么久没有收到画面帧 ⇒ 判定链路已经坏了。
         *
         * 3 秒是个很宽的余量：host 按目标帧率持续发帧，正常间隔是十几毫秒。
         */
        const val STALE_FRAME_AFTER_MS = 3_000L

        /**
         * 会话建立后多久**一帧都没画出来**，就认定"这次连接起不来"。
         *
         * ★ 与 [FIRST_FRAME_WATCHDOG_MS] 取同一个值，但两者管的不是同一件事：
         *   看门狗是"会话内定时自检"（收到 StreamHeader 之后才布防），
         *   这个是"**回前台时**用一次的快照判据"（不依赖看门狗有没有来得及布防）。
         *   两条路都留着，是为了让"StreamHeader 都没到"这种形态也有人管。
         *
         * 比 [STALE_FRAME_AFTER_MS] 宽得多，因为正常连接的首帧要 1~2 秒 ——
         * 用户切出去两秒又回来，不该被判成坏连接。
         */
        const val FIRST_FRAME_GRACE_MS = 8_000L

        /**
         * `connectionPreparing` 最多允许停留多久。
         *
         * 正常准备（重建运行时 + 建渲染器 + 建会话）不到一秒。12 秒是很大的余量 ——
         * 目的是**宁可晚一点救，也要让"卡住"最终能被发现**：这个标记一旦停在 true，
         * `connect()` 的第一行守卫会把用户每一次点击静默吃掉，界面看上去就是死的。
         */
        const val PREPARATION_WATCHDOG_MS = 12_000L

        /** 重力在这两个分量上都小于此值时，认为设备基本平放，不据此改判横竖。 */
        const val GRAVITY_FLAT_THRESHOLD = 1.5f

        /** Starting height for the shortcut panel before the real screen metrics are known. */
        const val SHORTCUT_PANEL_MAX_HEIGHT_DP = 260
        const val SYSTEM_INPUT_PANEL_HEIGHT_DP = 112

        /**
         * How much typed text the local echo keeps before the oldest characters are dropped.
         *
         * The text lives on the desktop now, so the field only has to stay readable and editable; a
         * generous cap keeps it usable without letting a long session grow it without bound.
         */
        const val SYSTEM_INPUT_ECHO_LIMIT = 160

        /**
         * Idle text for the type-in panel's delivery line.
         *
         * ★ It also states the empty-box Backspace rule: the field is visually empty then, and
         *   without a word about it the behaviour would look like a bug ("nothing left here, yet the
         *   PC keeps deleting") rather than the deliberate forwarding it is.
         */
        const val TYPING_STATUS_IDLE = "就绪 · 输入法打出的字符会送到电脑；空框继续退格也会删电脑端"

        /**
         * Extra zoom applied on top of the contain-fit.
         *
         * 1f = the whole desktop is visible with letterboxing, which is the promised default: no part
         * of the screen is cut off, and the user can pinch to zoom in (or out to [ViewportTransform.MINIMUM_SCALE]).
         */
        const val PORTRAIT_START_ZOOM = 1f

        /** Slack around the desktop that direct-touch still counts as a hit. */
        const val DIRECT_TOUCH_EDGE_PADDING_DP = 24

        /**
         * How much of the picture must stay on screen after a pan, in dp.
         *
         * Panning is deliberately free — the user asked to be able to park the desktop anywhere, black
         * bars on all four sides — so this is not a "no black edges" rule. It is only the sliver that
         * keeps the picture reachable: once less than this is left, it could not be dragged back.
         */
        const val KEEP_VISIBLE_DP = 48f

        /** Second attempt at raising the IME, in case the first one raced the window layout. */
        const val SYSTEM_INPUT_IME_RETRY_MS = 120L

        /** Windows Set-1 scancode for Return, used when a committed newline means "press Enter". */
        val REMOTE_ENTER = AndroidKeyMapper.WindowsKey(0x1C)
    }

}
