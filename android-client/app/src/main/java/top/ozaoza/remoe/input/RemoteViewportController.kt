package top.ozaoza.remoe.input

import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import kotlin.math.roundToInt

/**
 * Binds [ViewportTransform] to a pair of views: [inputView] (the touch surface) and [contentView]
 * (the video surface).
 *
 * ## Layout model
 *
 * The landscape/portrait switch is made by the **Activity's orientation**, not here: the caller asks
 * Android to rotate, the screen box arrives through [setRootSize] already in the new shape, and the
 * same contain-fit rule covers both orientations. Nothing is ever turned:
 *
 *  * the touch surface stays MATCH_PARENT, so a finger's coordinates are already in the one frame
 *    [ViewportTransform] works in — a drag pans along the axes the finger moved on, and a hit-test
 *    needs no correction in either orientation;
 *  * the picture is a plain centred child, never rotated — the desktop stays upright and the black
 *    bars absorb the slack, which is what makes it readable in the first place.
 *
 * The toolbars follow the Activity too (an upright phone puts a `TOP or END` toolbar on the physical
 * right edge, which is where a thumb expects it), so this class has nothing to do about them.
 *
 * ## Critical rule: never read the size back
 *
 * An earlier revision sized the content view *and* read `contentView.measuredWidth` as if it were the
 * desktop's natural size. Because this class writes that very size, every layout pass "discovered" a
 * larger desktop and scaled it up again — the picture ran away until it was cropped to a sliver.
 *
 * The natural size now comes from [setContentSize] (fed by the renderer), so this class has exactly
 * one source of truth for geometry.
 */
class RemoteViewportController(
    private val inputView: View,
    private val contentView: View,
) {
    private val transform = ViewportTransform()

    /**
     * The touch surface's layout slot, captured on the last [applyTransform].
     *
     * The slot is deliberately *not* overwritten by [applyTransform]; the overlay only needs to know
     * how much room it has so it can size its side buttons against the short edge of the screen.
     */
    private var viewportSlotWidthPx = 0
    private var viewportSlotHeightPx = 0

    /**
     * The screen box the surface covers. Supplied by the caller, which knows the container bounds.
     *
     * The surface is no longer transposed in any mode, so this is also the surface's own size — it is
     * kept as a separate field only because the controller must not read bounds back off a view it
     * also writes (that is the runaway-zoom bug described above, and it applies to the touch surface
     * just as much as to the picture).
     */
    private var rootWidth = 0
    private var rootHeight = 0

    /** Natural (unrotated) desktop size, supplied by the renderer. */
    private var naturalWidth = 0
    private var naturalHeight = 0

    // An opt-in dual SurfaceView/TextureView slot uses a stable buffer size. Never size a
    // decoder surface to the zoomed desktop: at 12x it can exceed the GPU texture limit.
    private var bufferWidth = 0
    private var bufferHeight = 0

    fun setVideoBufferSize(width: Int, height: Int) {
        if (width <= 1 || height <= 1 || (width == bufferWidth && height == bufferHeight)) return
        bufferWidth = width
        bufferHeight = height
        applyTransform()
    }

    /** Extra pointer slack outside the desktop, so reaching the very edge is easy. */
    var edgePaddingPx: Float = 0f

    /**
     * Guards against a layout feedback loop.
     *
     * [applyTransform] writes [contentView]'s layout parameters; Android then runs a layout pass,
     * which fires the caller's `OnLayoutChangeListener`, which calls [refresh] — straight back into
     * this method. Each round trip also reassigned `layoutParams`, so the loop never settled and it
     * fought any in-flight pinch: the zoom the user was dragging was overwritten by the re-entrant
     * pass before it could be drawn. One flag makes the nested pass a no-op.
     *
     * ★ The nested pass is only *safe to skip* when the outer one is writing the same values. That
     * holds for a plain feedback loop, but NOT when the re-entry comes from new geometry — a rotation
     * re-lays out the tree, and then the outer pass is still writing the old box while the nested one
     * wants the new one. Dropping the nested request left the transform on the previous orientation,
     * which is why the overlay cursor kept the landscape mapping after rotating to portrait.
     * [transformDirty] makes such a request replay instead of vanishing.
     */
    private var applyingTransform = false

    /** Set when [applyTransform] was asked to run while [applyingTransform] was already held. */
    private var transformDirty = false

    /**
     * How much of the picture must stay on screen in free-pan mode, in pixels.
     *
     * Free pan allows black bars around the desktop, but never lets it be dragged out of view.
     */
    var keepVisiblePx: Float
        get() = transform.keepVisiblePxValue()
        set(value) {
            transform.setKeepVisible(value)
            applyTransform()
        }

    /** True when the screen box is taller than it is wide. Derived, never a mode flag. */
    val isPortraitBox: Boolean get() = transform.portrait

    /** Current effective zoom (1 = whole desktop visible). Used for the status readout. */
    val zoomLabel: String get() = "%.2fx".format(transform.scale)

    /** Called by the renderer whenever the video resolution is known or changes. */
    fun setContentSize(width: Int, height: Int) {
        if (width <= 1 || height <= 1) return
        if (width == naturalWidth && height == naturalHeight) {
            // Resolution unchanged, but the viewport may have moved (orientation swap, keyboard);
            // re-apply so the picture follows instead of waiting for the next frame.
            applyTransform()
            return
        }
        naturalWidth = width
        naturalHeight = height
        applyTransform()
    }

    /** Natural desktop size, or 0 while the first video frame has not arrived yet. */
    val contentWidth: Int get() = naturalWidth
    val contentHeight: Int get() = naturalHeight

    /**
     * Re-reads the geometry after the screen box changed shape (the Activity's orientation flipped).
     *
     * The screen's shape is the only thing that distinguishes portrait from landscape here, and it
     * arrives through [setRootSize]; nothing is rotated and there is no mode to store. Kept as a
     * named method so a caller that has just asked the Activity to rotate has an obvious thing to
     * call once the new bounds land.
     */
    fun refreshGeometry() = applyTransform()

    /** Declares the screen box the surface covers. */
    fun setRootSize(width: Int, height: Int) {
        if (width <= 1 || height <= 1) return
        if (width == rootWidth && height == rootHeight) return
        rootWidth = width
        rootHeight = height
        applyTransform()
    }

    /** The surface size the current mode requires. The surface is never transposed, so this is the
     *  screen box in both modes. */
    fun requiredSurfaceWidth(): Int = rootWidth

    fun requiredSurfaceHeight(): Int = rootHeight

    /**
     * Converts a touch point from the touch layer's frame into the transform's frame.
     *
     * The identity, because there is only one frame: the touch surface is MATCH_PARENT in every mode
     * and the picture is drawn upright inside it, so a finger's coordinates are already expressed in
     * the frame [ViewportTransform] is configured with.
     */
    fun toTransformFrame(point: TouchGestureEngine.Point): TouchGestureEngine.Point = point

    /**
     * Sets the zoom so the entire desktop is visible.
     *
     * [extraZoom] of 1f is exactly "fit"; it is exposed so callers can start slightly zoomed in, but
     * the default for both orientations is now 1 (show everything), which is what the user asked for.
     */
    fun resetForFit(extraZoom: Float = 1f) {
        transform.reset()
        if (extraZoom != 1f) transform.setScaleAnchored(extraZoom)
        applyTransform()
    }

    /** Resets zoom and pan to the plain contain-fit, keeping the current rotation. */
    fun reset() = resetForFit()

    fun zoomBy(
        scaleFactor: Float,
        focusX: Float,
        focusY: Float,
        focusDeltaX: Float,
        focusDeltaY: Float,
    ) {
        syncSurface()
        transform.zoomBy(
            scaleFactor,
            ViewportTransform.Point(focusX, focusY),
            ViewportTransform.Point(focusDeltaX, focusDeltaY),
            transform.surfaceWidth(),
            transform.surfaceHeight(),
        )
        applyTransform()
    }

    fun panBy(deltaX: Float, deltaY: Float): Boolean {
        syncSurface()
        val consumed = transform.panBy(deltaX, deltaY)
        if (consumed) applyTransform()
        return consumed
    }

    /**
     * True when the picture has travel under the current pan policy. Free pan usually has travel
     * at fit; edge-bounded pan has it only on an overflowing axis above fit.
     */
    fun canPan(): Boolean {
        if (naturalWidth <= 1 || naturalHeight <= 1) return false
        syncSurface()
        return transform.canPan()
    }

    fun remoteCoordinates(point: TouchGestureEngine.Point): Pair<Int, Int>? {
        val mapped = mapToContent(point) ?: return null
        return normalize(mapped.x, naturalWidth) to normalize(mapped.y, naturalHeight)
    }

    /**
     * True when the point is close enough to the desktop to start a gesture.
     *
     * Deliberately generous. A gesture is *initiated* here and interpreted later, so refusing a
     * start because the first finger landed on the letterbox would throw away the whole gesture —
     * including the two-finger pinch and pan that are the only way to reach the desktop edges in the
     * first place. The pointer itself is still resolved point-by-point through [remoteCoordinates],
     * which stays strict, so nothing outside the desktop can be clicked by accident.
     */
    fun acceptsRemoteCoordinates(point: TouchGestureEngine.Point): Boolean =
        naturalWidth > 1 && naturalHeight > 1 && fitsWithinGestureMargin(point)

    /**
     * Whether the point maps onto the desktop, with [edgePaddingPx] of slack plus a fixed margin so
     * the look-and-feel of "the finger is basically on the picture" survives a heavy letterbox.
     */
    private fun fitsWithinGestureMargin(point: TouchGestureEngine.Point): Boolean {
        val mapped = mapToContent(point)
        if (mapped == null) {
            // Outside the picture entirely. Accept anything inside the surface, because a gesture
            // may be about to turn into the pinch/pan that brings the desktop back under the finger
            // — and in portrait viewing most of the screen *is* letterbox, so refusing here would
            // reject the very two-finger gestures the user needs. When the surface size is not known
            // yet (before the first frame) fall back to accepting, so an early gesture is not lost.
            val surfaceW = transform.surfaceWidth()
            val surfaceH = transform.surfaceHeight()
            if (surfaceW <= 1 || surfaceH <= 1) return true
            return point.x >= -edgePaddingPx && point.y >= -edgePaddingPx &&
                point.x <= surfaceW + edgePaddingPx &&
                point.y <= surfaceH + edgePaddingPx
        }
        val slack = edgePaddingPx
        return mapped.x >= -slack && mapped.x <= naturalWidth - 1f + slack &&
            mapped.y >= -slack && mapped.y <= naturalHeight - 1f + slack
    }

    /**
     * Trackpad motion: converts a screen-space drag distance into remote pointer movement.
     *
     * The delta arrives in display space — the touch surface carries the counter-rotation precisely so
     * that every handler can work there — and the desktop is drawn in that same space, so the delta is
     * applied directly. Rotating it again here (as an earlier revision did) would send the pointer
     * along the wrong axis, which is exactly the "the cursor goes sideways when I drag up" symptom.
     */
    fun moveRemotePointer(
        deltaX: Float,
        deltaY: Float,
        currentX: Int,
        currentY: Int,
        result: IntArray,
    ): Boolean {
        if (naturalWidth <= 1 || naturalHeight <= 1) return false
        val drawnWidth = transform.displayedWidth()
        val drawnHeight = transform.displayedHeight()
        if (drawnWidth <= 1f || drawnHeight <= 1f) return false
        result[0] = (currentX + deltaX * 65_535f / drawnWidth).toInt().coerceIn(0, 65_535)
        result[1] = (currentY + deltaY * 65_535f / drawnHeight).toInt().coerceIn(0, 65_535)
        return true
    }

    /**
     * Maps a remote pointer position to screen coordinates, so the cursor can be drawn on it.
     *
     * The picture is drawn as `centre + pan + (local * absolute)`, all in the one frame the touch
     * surface and the on-screen picture share, and the cursor is positioned in that same frame — so
     * this is a straight evaluation of that expression with no frame conversion at all.
     */
    fun viewCoordinates(
        remoteX: Int,
        remoteY: Int,
        onCoordinates: (Float, Float) -> Unit,
    ): Boolean {
        if (naturalWidth <= 1 || naturalHeight <= 1) return false
        if (rootWidth <= 1 || rootHeight <= 1) return false
        val contentX = remoteX.coerceIn(0, 65_535) * (naturalWidth - 1f) / 65_535f
        val contentY = remoteY.coerceIn(0, 65_535) * (naturalHeight - 1f) / 65_535f
        return transform.mapFromContent(contentX, contentY, onCoordinates)
    }

    /** Reasserts the transform after a layout change. */
    fun refresh() = applyTransform()

    /**
     * The current zoom + pan, stamped with the geometry they are valid for.
     *
     * Taken by the caller across a reconnect: the transform object itself does not survive (the whole
     * renderer is rebuilt), but these numbers plus the geometry they were measured against do, and
     * [ViewportState.matches] is what decides whether replaying them is meaningful.
     */
    fun snapshotState(): ViewportTransform.ViewportState = transform.snapshot()

    /**
     * Replays a saved zoom + pan and lays the picture out accordingly.
     *
     * ★ The caller must have already checked [ViewportState.matches] against the geometry that is
     *   current **now**. This method only applies; it deliberately knows nothing about whether the
     *   state is still relevant, because only the caller knows what the peer just reported.
     */
    fun restoreState(state: ViewportTransform.ViewportState) {
        transform.restore(state)
        applyTransform()
    }

    /**
     * Pushes the surface box into the transform without touching the layout.
     *
     * Used by gesture paths, which only need the geometry to be current; [applyTransform] is the one
     * that also writes layout parameters, and it must not be called mid-gesture.
     */
    private fun syncSurface() {
        val width = transform.surfaceWidth()
        val height = transform.surfaceHeight()
        if (width > 1 && height > 1) transform.setViewport(width, height)
    }

    /** The layout slot the touch surface occupies, in pixels. Used to size the side buttons. */
    val slotWidthPx: Int get() = viewportSlotWidthPx
    val slotHeightPx: Int get() = viewportSlotHeightPx

    /**
     * Sizes and positions the picture.
     *
     * ## Why nothing is rotated here
     *
     * A desktop remote-control viewer does not turn the picture when you hold the phone upright: the
     * desktop stays upright (that is the whole point — the text has to stay readable) and only the
     * *screen shape* changes, which the Activity's orientation delivers. So this method turns no view
     * at all. It:
     *
     *  1. keeps the touch surface at the screen box (MATCH_PARENT in effect), so finger coordinates
     *     are already in the frame [ViewportTransform] works in;
     *  2. configures the transform with the natural size and the screen box;
     *  3. lays the picture out at the video's **own** aspect ratio, scaled by the resulting zoom and
     *     offset by the pan.
     *
     * The third step is why the picture box must keep the video's aspect: a `TextureView` stretches
     * its surface to whatever box it is handed, so any box that is not the video's shape would
     * *squash* the desktop rather than fit it.
     */
    private fun applyTransform() {
        if (applyingTransform) {
            // ★ A nested request must NOT be dropped — it has to be replayed.
            //
            // `writeTransform` writes the picture's layout parameters, and on Android writing layout
            // parameters *during* a layout pass schedules another traversal. That traversal re-enters
            // the root's layout listener, which calls back into here while `applyingTransform` is
            // still set. Returning silently meant the second pass changed nothing at all: the
            // transform kept describing the box from *before* the rotation, and because the overlay
            // cursor is positioned from that transform, it was drawn with the old orientation's
            // mapping — exactly the "after rotating to portrait the cursor no longer lines up with the
            // mouse" report. A two-finger zoom appeared to fix it only because that path calls
            // `applyTransform` again once the flag has cleared.
            transformDirty = true
            return
        }
        if (naturalWidth <= 1 || naturalHeight <= 1) return
        if (rootWidth <= 1 || rootHeight <= 1) {
            // First layout pass: no usable bounds yet.
            return
        }
        applyingTransform = true
        try {
            // Bounded to two passes: one for the original request, one for a request that arrived
            // while it was being written. The bound keeps a pathological caller from spinning.
            repeat(2) {
                transformDirty = false
                writeTransform()
                if (!transformDirty) return
            }
        } finally {
            applyingTransform = false
        }
    }

    private fun writeTransform() {
        viewportSlotWidthPx = rootWidth
        viewportSlotHeightPx = rootHeight

        // 1. The touch surface covers the screen in both modes — never transposed, never turned.
        applySurfaceSize(rootWidth, rootHeight)
        inputView.rotation = 0f
        inputView.pivotX = rootWidth / 2f
        inputView.pivotY = rootHeight / 2f
        inputView.scaleX = 1f
        inputView.scaleY = 1f
        inputView.translationX = 0f
        inputView.translationY = 0f

        // 2. The screen shape (portrait or landscape) is entirely in the box; the transform derives
        //    everything from it, so there is no mode flag to push through.
        transform.configure(
            naturalWidth,
            naturalHeight,
            rootWidth,
            rootHeight,
        )

        val params = contentView.layoutParams as? FrameLayout.LayoutParams ?: return

        // 3. The picture keeps the video's own aspect ratio, sized by the current zoom.
        val drawScale = absoluteDrawScale()
        val drawnWidth = naturalWidth * drawScale
        val drawnHeight = naturalHeight * drawScale
        // Scale the whole slot into exactly the same desktop rectangle used for hit tests,
        // even when the coded frame is downscaled. Keep the legacy SDR-only layout intact.
        val targetWidth = if (bufferWidth > 0) bufferWidth else drawnWidth.roundToInt().coerceAtLeast(1)
        val targetHeight = if (bufferHeight > 0) bufferHeight else drawnHeight.roundToInt().coerceAtLeast(1)

        // Only reassign the layout parameters when something actually changed. Reassigning them on
        // every frame invalidates layout each time, which is what let a pan/pinch be interrupted by a
        // re-entrant layout pass.
        if (params.width != targetWidth || params.height != targetHeight ||
            params.gravity != Gravity.CENTER
        ) {
            params.width = targetWidth
            params.height = targetHeight
            params.gravity = Gravity.CENTER
            contentView.layoutParams = params
        }

        // Fitting *to scale* would round-trip through the integer layout size and drift the picture
        // (that is the "grew 1.25x per pass" failure). Dividing the exact target by what the layout
        // actually produced pins the drawn size to `drawnWidth/Height` regardless of rounding.
        val measuredWidth = targetWidth.toFloat().coerceAtLeast(1f)
        val measuredHeight = targetHeight.toFloat().coerceAtLeast(1f)
        contentView.pivotX = measuredWidth / 2f
        contentView.pivotY = measuredHeight / 2f
        contentView.scaleX = drawnWidth / measuredWidth
        contentView.scaleY = drawnHeight / measuredHeight
        contentView.rotation = 0f
        contentView.translationX = transform.translationX
        contentView.translationY = transform.translationY
    }

    /** Gives the touch surface a concrete size, centred, so its centre is the screen centre. */
    private fun applySurfaceSize(width: Int, height: Int) {
        val params = inputView.layoutParams
        if (params.width != width || params.height != height) {
            params.width = width
            params.height = height
            if (params is FrameLayout.LayoutParams && params.gravity != Gravity.CENTER) {
                params.gravity = Gravity.CENTER
            }
            inputView.layoutParams = params
        }
    }

    /**
     * The uniform drawn-size multiplier, i.e. the transform's own absolute zoom.
     *
     * This must be the *same* number the transform uses, or the picture would be drawn at one size
     * while taps are hit-tested at another — the classic "the cursor is offset from my finger".
     */
    private fun absoluteDrawScale(): Float = transform.absoluteScale()

    private fun mapToContent(point: TouchGestureEngine.Point): ViewportTransform.Point? =
        transform.mapToContent(
            ViewportTransform.Point(point.x, point.y),
            transform.surfaceWidth(),
            transform.surfaceHeight(),
        )

    private fun normalize(value: Float, size: Int): Int =
        (value.coerceIn(0f, (size - 1).toFloat()) * 65_535f / (size - 1)).toInt()
}
