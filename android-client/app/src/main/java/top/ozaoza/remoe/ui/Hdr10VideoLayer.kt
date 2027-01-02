package top.ozaoza.remoe.ui

import android.content.Context
import android.graphics.Color
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import android.view.Display
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewTreeObserver
import android.widget.FrameLayout

/** A single viewport slot for both renderers. All state and callbacks here are main-thread only. */
internal class Hdr10VideoLayer(
    context: Context,
    private val sdr: View,
) : FrameLayout(context), SurfaceHolder.Callback, DisplayManager.DisplayListener {
    private val hdr = SurfaceView(context).apply {
        // Default Z order: behind the window. Never place it above the controls/TextureView.
        isFocusable = false
        isClickable = false
        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
    }
    // SurfaceView can receive buffers before MediaCodec reports its first rendered frame. Keep its
    // window hole opaque until that callback, even if the SDR TextureView is between buffers.
    private val cover = View(context).apply { setBackgroundColor(Color.BLACK) }
    private val displayManager = context.getSystemService(DisplayManager::class.java)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val preDraw = ViewTreeObserver.OnPreDrawListener {
        updateSurface()
        true
    }
    private var observedTree: ViewTreeObserver? = null
    private var publish: ((Surface?, Display?) -> Unit)? = null
    private var enabled = true
    private var sdrReady = false
    private var surfaceReady = false
    private var publishedSurface: Surface? = null
    private var publishedDisplayId: Int? = null

    init {
        hdr.holder.addCallback(this)
        addView(hdr, fillSlot())
        addView(cover, fillSlot())
        addView(sdr, fillSlot())
    }

    fun bind(publishSurface: (Surface?, Display?) -> Unit) {
        publish = publishSurface
        updateSurface()
    }

    fun onSdrFrameDrawn() {
        sdrReady = true
        // Wait for the next layout/draw to use the same viewport as the picture and hit tests.
        invalidate()
    }

    private var showPending = false

    fun setHdrActive(active: Boolean) {
        showPending = active
        if (!active) {
            restoreSdr()
            return
        }
        if (!enabled || publishedSurface == null) return
        val screen = display
        if (screen == null || !screen.isValid || screen.displayId != publishedDisplayId ||
            publishedSurface?.isValid != true || !isHardwareAccelerated
        ) {
            withdrawSurface()
            return
        }
        if (!hasAlignedGeometry()) return // next pre-draw after resize
        showPending = false
        cover.visibility = View.INVISIBLE
        // INVISIBLE/GONE would destroy TextureView's SurfaceTexture. Keep it attached and
        // VISIBLE so the SDR decoder can resume without recreating the EGL surface.
        sdr.alpha = 0f
    }

    fun disableHdr() {
        if (!enabled) return
        enabled = false
        withdrawSurface()
        hdr.visibility = View.INVISIBLE
    }

    private fun withdrawSurface() {
        showPending = false
        restoreSdr()
        val wasPublished = publishedSurface != null
        publishedSurface = null
        publishedDisplayId = null
        if (wasPublished) publish?.invoke(null, null)
    }

    fun unbind() {
        publish = null
        disableHdr()
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        observedTree = viewTreeObserver.also { it.addOnPreDrawListener(preDraw) }
        displayManager?.registerDisplayListener(this, mainHandler)
    }

    override fun onDetachedFromWindow() {
        observedTree?.takeIf { it.isAlive }?.removeOnPreDrawListener(preDraw)
        observedTree = null
        displayManager?.unregisterDisplayListener(this)
        withdrawSurface()
        super.onDetachedFromWindow()
    }

    override fun surfaceCreated(holder: SurfaceHolder) = Unit

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        surfaceReady = width > 1 && height > 1
        // A new layout can change both this callback and the touch mapping in the same traversal.
        invalidate()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceReady = false
        // A queued first-frame callback must not uncover a destroyed/replaced Surface.
        if (publishedSurface != null) withdrawSurface()
    }

    override fun onDisplayAdded(displayId: Int) = Unit

    override fun onDisplayChanged(displayId: Int) {
        if (display?.displayId == displayId || publishedDisplayId == displayId) {
            // Use the same callback even when the Surface/ID did not change: capability may have.
            updateSurface(refreshDisplay = true)
        }
    }

    override fun onDisplayRemoved(displayId: Int) {
        if (publishedDisplayId == displayId) withdrawSurface()
    }

    private fun updateSurface(refreshDisplay: Boolean = false) {
        val deliver = publish ?: return
        if (!enabled || !sdrReady) return
        val surface = hdr.holder.surface
        val screen = display
        if (!surfaceReady || !surface.isValid || screen == null || !screen.isValid || !isHardwareAccelerated
        ) {
            if (publishedSurface != null) withdrawSurface()
            return
        }
        if (publishedSurface != null &&
            (publishedDisplayId != screen.displayId || publishedSurface !== surface)
        ) {
            withdrawSurface()
        }
        // An intermediate layout is not a change in the monitor’s HDR capability.
        if (publishedSurface == null && !hasAlignedGeometry()) return
        if (showPending) setHdrActive(true)
        if (publishedSurface == null || refreshDisplay) {
            publishedSurface = surface
            publishedDisplayId = screen.displayId
            deliver(surface, screen)
        }
    }

    // The full-screen parent clips both pictures. Only their local rectangles and axes must
    // coincide: a valid zoom may place any or all four picture edges outside the viewport.
    internal fun hasAlignedGeometry(): Boolean {
        val videoLayer = parent as? View ?: return false
        return videoLayer.width > 1 && videoLayer.height > 1 && videoLayer.matrix.isIdentity &&
            width > 1 && height > 1 &&
            sdr.width == width && sdr.height == height && hdr.width == width && hdr.height == height &&
            sdr.left == hdr.left && sdr.top == hdr.top && sdr.matrix.isIdentity && hdr.matrix.isIdentity &&
            rotation == 0f && rotationX == 0f && rotationY == 0f &&
            scaleX.isFinite() && scaleX > 0f && scaleY.isFinite() && scaleY > 0f &&
            translationX.isFinite() && translationY.isFinite()
    }

    private fun restoreSdr() {
        sdr.alpha = 1f
        cover.visibility = View.VISIBLE
    }

    private fun fillSlot() = LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT)
}
