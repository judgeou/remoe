package top.ozaoza.remoe.ui

import android.app.Application
import android.view.Gravity
import android.view.View
import android.widget.FrameLayout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import top.ozaoza.remoe.input.RemoteViewportController
import top.ozaoza.remoe.input.ViewportTransform

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class Hdr10ViewportTest {
    private val app = RuntimeEnvironment.getApplication()
    private val parent = FrameLayout(app)
    private val sdr = View(app)
    private val slot = Hdr10VideoLayer(app, sdr)
    private val input = View(app)
    private val viewport = RemoteViewportController(input, slot)

    init {
        parent.addView(slot, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
        parent.addView(input, FrameLayout.LayoutParams(-1, -1))
        viewport.setVideoBufferSize(3440, 1440)
        viewport.setContentSize(3440, 1440)
    }

    private fun layout(w: Int, h: Int) {
        viewport.setRootSize(w, h)
        parent.measure(View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(h, View.MeasureSpec.EXACTLY))
        parent.layout(0, 0, w, h)
    }

    private fun checkMapping() {
        assertTrue(slot.hasAlignedGeometry())
        // Corner + centre + opposite corner must follow the same transform as the cursor,
        // including when those points are clipped outside the window.
        for (p in listOf(0, 32768, 65535)) {
            assertTrue(viewport.viewCoordinates(p, p) { x, y ->
                val px = (p / 65535f) * 3439f / 3440f * slot.width
                val py = (p / 65535f) * 1439f / 1440f * slot.height
                assertEquals(x, slot.x + slot.pivotX + (px - slot.pivotX) * slot.scaleX, 0.55f)
                assertEquals(y, slot.y + slot.pivotY + (py - slot.pivotY) * slot.scaleY, 0.55f)
            })
        }
    }

    @Test fun restoredPortraitCropDoesNotRequireLandscapeFirst() {
        layout(1280, 2800)
        viewport.restoreState(ViewportTransform.ViewportState(
            3.6048272f, -1229f, -354f, 3440, 1440, 1280, 2800,
        ))
        layout(1280, 2800)
        assertTrue(slot.width * slot.scaleX > 4500f)
        assertTrue(slot.x + slot.pivotX * (1f - slot.scaleX) < 0f)
        checkMapping()
    }

    @Test fun pinchAndPanAcrossBothOrientationsKeepTheSameSurfaces() {
        val surface = slot.getChildAt(0)
        for ((w, h) in listOf(1280 to 2800, 2800 to 1280, 1280 to 2800)) {
            layout(w, h)
            viewport.resetForFit()
            for (scale in listOf(0.35f, 1f, 1.27f, 3.6048272f, 12f)) {
                viewport.resetForFit()
                viewport.zoomBy(scale, w * 0.4f, h * 0.65f, 0f, 0f)
                for (x in listOf(-100000f, 100000f)) for (y in listOf(-100000f, 100000f)) {
                    viewport.panBy(x, y)
                    layout(w, h)
                    assertEquals(3440, slot.width)
                    assertEquals(1440, slot.height)
                    assertTrue(surface === slot.getChildAt(0))
                    checkMapping()
                }
            }
        }
    }

    @Test fun smallerCodedFrameDoesNotChangeDesktopCoordinates() {
        layout(2800, 1280)
        viewport.resetForFit(12f)
        viewport.setVideoBufferSize(1720, 720)
        layout(2800, 1280)
        assertEquals(1720, slot.width)
        assertEquals(720, slot.height)
        assertTrue(slot.width * slot.scaleX > 32000f)
        checkMapping()
    }

    @Test fun transientSurfaceLossDoesNotHideTheViewNeededForRecovery() {
        val hdr = slot.getChildAt(0) as android.view.SurfaceView
        layout(1280, 2800)
        slot.surfaceChanged(hdr.holder, 1, 3440, 1440)
        slot.surfaceDestroyed(hdr.holder)
        assertEquals(View.VISIBLE, hdr.visibility)
        assertEquals(1f, sdr.alpha, 0f)
        layout(2800, 1280)
        slot.surfaceChanged(hdr.holder, 1, 3440, 1440)
        assertTrue(slot.hasAlignedGeometry())
        assertEquals(View.VISIBLE, hdr.visibility)
        slot.unbind()
        assertEquals(View.INVISIBLE, hdr.visibility)
    }

    @Test fun independentLayerChangesAreStillRejected() {
        layout(1280, 2800)
        assertTrue(slot.hasAlignedGeometry())
        sdr.translationX = 15f
        assertFalse(slot.hasAlignedGeometry())
        sdr.translationX = 0f
        slot.scaleY = 0f
        assertFalse(slot.hasAlignedGeometry())
    }

    @Test fun sdrOnlyStillUsesTheOriginalRoundedLayout() {
        val plain = View(app)
        parent.addView(plain, FrameLayout.LayoutParams(-1, -1))
        val normal = RemoteViewportController(input, plain)
        normal.setRootSize(1280, 2800)
        normal.setContentSize(3440, 1440)
        normal.resetForFit(2f)
        assertEquals(2560, plain.layoutParams.width)
        assertEquals(1072, plain.layoutParams.height)
    }
}
